// fs, store and log modules: everything that touches local files.
//
// fs: the runtime checks the path argument lexically before the handler
// runs. The handler resolves symlinks (weakly_canonical) on the main thread
// and checks the resolved path again, then does the I/O on the task pool.
// On POSIX file opens walk the resolved path using held directory handles.
#include <fcntl.h>
#include <sys/stat.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>

#include "safety/owner_link.h"
#include "std_modules.h"

#if defined(_WIN32)
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace tureen::mod {

namespace {

constexpr size_t kMaxText = 16u << 20;
constexpr size_t kMaxRead = 256u << 20;
constexpr size_t kMaxDirEntries = 65536;
constexpr size_t kMaxWatchEntries = 10000;
constexpr size_t kMaxWatchesPerWindow = 64;


// ---- file handles ----

struct File {
  int fd = -1;
  ~File() {
    if (fd >= 0) {
#if defined(_WIN32)
      _close(fd);
#else
      ::close(fd);
#endif
    }
  }
};

#if !defined(_WIN32)
int open_dir(const fs::path &p, File &dir, bool create = false, const fs::path &first_creatable = "/") {
  if (!p.is_absolute()) return EINVAL;
#if defined(__linux__)
  constexpr int flags = O_PATH | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;
#else
  constexpr int flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;
#endif
  dir.fd = ::open("/", flags);
  if (dir.fd < 0) return errno;
  size_t prefix_length = 0;
  for (const auto &part : p.relative_path()) {
    if (part.empty() || part == ".") continue;
    if (part == "..") return EACCES;
    prefix_length += part.native().size() + 1;
    int child = ::openat(dir.fd, part.c_str(), flags);
    if (child < 0 && errno == ENOENT && create) {
      if (prefix_length < first_creatable.native().size()) return EACCES;
      if (::mkdirat(dir.fd, part.c_str(), 0777) != 0 && errno != EEXIST) return errno;
      child = ::openat(dir.fd, part.c_str(), flags);
    }
    if (child < 0) return errno;
    ::close(dir.fd);
    dir.fd = child;
  }
  return 0;
}

int stat_at(const fs::path &p, struct stat &st) {
  File parent;
  if (int e = open_dir(p.parent_path(), parent)) return e;
  return ::fstatat(parent.fd, p.filename().empty() ? "." : p.filename().c_str(), &st, AT_SYMLINK_NOFOLLOW) ? errno : 0;
}
#endif

#if defined(_WIN32)
// True if `path` names the file open as `fd` (also through another name or link).
bool same_file(int fd, const std::wstring &path) {
  HANDLE a = reinterpret_cast<HANDLE>(_get_osfhandle(fd));
  HANDLE b = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                         OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (a == INVALID_HANDLE_VALUE || b == INVALID_HANDLE_VALUE) {
    if (b != INVALID_HANDLE_VALUE) CloseHandle(b);
    return false;
  }
  BY_HANDLE_FILE_INFORMATION x{}, y{};
  bool same = GetFileInformationByHandle(a, &x) && GetFileInformationByHandle(b, &y) &&
              x.dwVolumeSerialNumber == y.dwVolumeSerialNumber && x.nFileIndexHigh == y.nFileIndexHigh &&
              x.nFileIndexLow == y.nFileIndexLow;
  CloseHandle(b);
  return same;
}
#endif

int open_file(const std::string &path, bool write, bool append, bool create_new, File &f, int source = -1) {
#if defined(_WIN32)
  int flags = _O_BINARY | _O_NOINHERIT;
  if (!write) flags |= _O_RDONLY;
  else flags |= _O_WRONLY | _O_CREAT | (create_new ? _O_EXCL : 0) | (append ? _O_APPEND : _O_TRUNC);
  std::wstring w = fs::u8path(path).wstring();
  if (source >= 0 && same_file(source, w)) return EINVAL;  // truncating it would lose the source
  f.fd = _wopen(w.c_str(), flags, _S_IREAD | _S_IWRITE);
#else
  int flags = O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
  if (!write) flags |= O_RDONLY;
  else flags |= O_WRONLY | O_CREAT | (create_new ? O_EXCL : 0) | (append ? O_APPEND : 0);
  fs::path p(path);
  if (!p.is_absolute()) return EINVAL;
  File parent;
  if (int e = open_dir(p.parent_path(), parent)) return e;
  f.fd = ::openat(parent.fd, p.filename().c_str(), flags, 0666);
  if (f.fd >= 0) {
    struct stat st;
    if (::fstat(f.fd, &st) != 0) return errno;
    if (!S_ISREG(st.st_mode)) return S_ISDIR(st.st_mode) ? EISDIR : EINVAL;
    if (source >= 0) {
      struct stat src;
      if (::fstat(source, &src) != 0) return errno;
      if (src.st_dev == st.st_dev && src.st_ino == st.st_ino) return EINVAL;
    }
    if (write && !append && ::ftruncate(f.fd, 0) != 0) return errno;
  }
#endif
  return f.fd < 0 ? errno : 0;
}

int read_fd(int fd, std::string &out, size_t max, uint64_t offset) {
#if defined(_WIN32)
  if (offset && _lseeki64(fd, static_cast<__int64>(offset), SEEK_SET) < 0) return errno;
#else
  if (offset && ::lseek(fd, static_cast<off_t>(offset), SEEK_SET) < 0) return errno;
#endif
  char buf[65536];
  while (out.size() < max) {
    size_t want = (std::min)(sizeof(buf), max - out.size());
#if defined(_WIN32)
    int n = _read(fd, buf, static_cast<unsigned>(want));
#else
    ssize_t n = ::read(fd, buf, want);
    if (n < 0 && errno == EINTR) continue;
#endif
    if (n < 0) return errno;
    if (n == 0) break;
    out.append(buf, static_cast<size_t>(n));
  }
  return 0;
}

int write_fd(int fd, std::string_view data) {
  size_t off = 0;
  while (off < data.size()) {
    size_t want = std::min<size_t>(data.size() - off, 1u << 20);
#if defined(_WIN32)
    int n = _write(fd, data.data() + off, static_cast<unsigned>(want));
#else
    ssize_t n = ::write(fd, data.data() + off, want);
    if (n < 0 && errno == EINTR) continue;
#endif
    if (n < 0) return errno;
    off += static_cast<size_t>(n);
  }
  return 0;
}

int errno_of(const std::error_code &ec) {
  if (ec == std::errc::no_such_file_or_directory) return ENOENT;
  if (ec == std::errc::file_exists) return EEXIST;
  if (ec == std::errc::permission_denied) return EACCES;
  if (ec == std::errc::directory_not_empty) return ENOTEMPTY;
  if (ec == std::errc::not_a_directory) return ENOTDIR;
  if (ec == std::errc::is_a_directory) return EISDIR;
  if (ec.category() == std::generic_category() || ec.category() == std::system_category()) {
#if !defined(_WIN32)
    return ec.value();
#endif
  }
  return EIO;
}

const char *type_name(fs::file_type t) {
  switch (t) {
    case fs::file_type::regular: return "file";
    case fs::file_type::directory: return "dir";
    case fs::file_type::symlink: return "symlink";
    default: return "other";
  }
}

#if !defined(__linux__)
int64_t mtime_ms(const fs::path &p) {
#if defined(_WIN32)
  std::error_code ec;
  auto t = fs::last_write_time(p, ec);
  if (ec) return 0;
  // file_time_type on MSVC counts 100 ns since 1601-01-01.
  return std::chrono::duration_cast<std::chrono::milliseconds>(t.time_since_epoch()).count() - 11644473600000LL;
#else
  struct stat st;
  if (::lstat(p.c_str(), &st) != 0) return 0;
#if defined(__APPLE__)
  return static_cast<int64_t>(st.st_mtimespec.tv_sec) * 1000 + st.st_mtimespec.tv_nsec / 1000000;
#else
  return static_cast<int64_t>(st.st_mtim.tv_sec) * 1000 + st.st_mtim.tv_nsec / 1000000;
#endif
#endif
}
#endif

// Resolves the path argument `key`, checks the resolved path and returns it.
std::optional<std::string> checked(Runtime &rt, Request &r, const char *key, const char *permission) {
  const json::Value *v = r.args.get(key);
  if (v && !allow_path(rt, r, permission, v->text())) return std::nullopt;
  auto p = v ? resolve_path(v->text()) : std::nullopt;
  if (!p) {
    r.responder.respond(Result::error(code::kInvalidArgument, std::string(key) + ": expected an absolute path"));
    return std::nullopt;
  }
  if (!allow_path(rt, r, permission, *p)) return std::nullopt;
  return p;
}

bool flag(const Request &r, const char *k) {
  const json::Value *v = r.args.get(k);
  return v && v->is_bool() && v->as_bool();
}

void run_io(Runtime &rt, Request &r, std::function<Result()> fn) {
  Responder resp = r.responder;
  if (!rt.submit([resp, fn = std::move(fn)] { resp.respond(fn()); }))
    r.responder.respond(Result::error(code::kBusy, "the task queue is full"));
}

// ---- watches ----

struct WatchState {
  uint64_t id = 0, window = 0;
  std::string path;
  bool recursive = false;
  std::atomic<bool> stop{false};
  std::atomic<bool> posted{false};
};

struct Snapshot {
  std::map<std::string, std::pair<int64_t, uintmax_t>> entries;  // path -> mtime, size
};

Snapshot scan(const WatchState &w) {
  Snapshot s;
  std::error_code ec;
  fs::path root = fs::u8path(w.path);
#if defined(__linux__)
  auto add = [&](const fs::path &p, const struct stat &st) {
    s.entries[p.u8string()] = {static_cast<int64_t>(st.st_mtim.tv_sec) * 1000 + st.st_mtim.tv_nsec / 1000000,
                               S_ISREG(st.st_mode) ? static_cast<uintmax_t>(st.st_size) : 0};
  };
  struct stat st;
  if (stat_at(root, st)) return s;
  add(root, st);
  if (!S_ISDIR(st.st_mode)) return s;
  std::vector<fs::path> pending{root};
  while (!pending.empty() && s.entries.size() < kMaxWatchEntries && !w.stop.load()) {
    fs::path p = std::move(pending.back());
    pending.pop_back();
    File dir;
    if (open_dir(p, dir)) continue;
    fs::path handle = fs::path("/proc/self/fd") / std::to_string(dir.fd);
    for (fs::directory_iterator it(handle, ec), end; !ec && it != end && s.entries.size() < kMaxWatchEntries;
         it.increment(ec)) {
      fs::path name = it->path().filename();
      if (::fstatat(dir.fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
      auto child = p / name;
      add(child, st);
      if (w.recursive && S_ISDIR(st.st_mode)) pending.push_back(std::move(child));
    }
  }
#else
  auto add = [&](const fs::path &p) {
    std::error_code e2;
    uintmax_t size = fs::is_regular_file(fs::symlink_status(p, e2)) ? fs::file_size(p, e2) : 0;
    s.entries[p.u8string()] = {mtime_ms(p), e2 ? 0 : size};
  };
  if (!fs::exists(fs::symlink_status(root, ec))) return s;
  add(root);
  if (!fs::is_directory(fs::symlink_status(root, ec))) return s;
  if (w.recursive) {
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end && s.entries.size() < kMaxWatchEntries; it.increment(ec))
      add(it->path());
  } else {
    for (fs::directory_iterator it(root, ec), end; !ec && it != end && s.entries.size() < kMaxWatchEntries;
         it.increment(ec))
      add(it->path());
  }
#endif
  return s;
}

// Owned by the fs operations, so it dies with the Runtime that holds them, on
// the main thread. Watch threads never hold a pointer to it or to the
// Runtime: they reach both only through `link`, which the destructor severs
// first, so a scan that finishes later is dropped.
struct WatchRegistry {
  explicit WatchRegistry(Runtime &r) : rt(r) {}
  WatchRegistry(const WatchRegistry &) = delete;
  WatchRegistry &operator=(const WatchRegistry &) = delete;
  ~WatchRegistry() {
    link->sever();
    for (auto &kv : watches) kv.second->stop = true;
  }

  Runtime &rt;
  std::map<uint64_t, std::shared_ptr<WatchState>> watches;  // main thread only
  uint64_t next = 1;
  const std::shared_ptr<safety::OwnerLink<WatchRegistry>> link =
      std::make_shared<safety::OwnerLink<WatchRegistry>>(*this);
};

using WatchLink = std::shared_ptr<safety::OwnerLink<WatchRegistry>>;

// Replies to fs.watch after the first scan, so every change made after the
// call returns is reported. Runs on a detached thread until the watch stops
// or its registry is gone.
void watch_loop(WatchLink link, std::shared_ptr<WatchState> st, Responder resp) {
  Snapshot prev = scan(*st);
  resp.respond(Result::ok(json::Value::number(static_cast<int64_t>(st->id))));
  while (!st->stop.load()) {
    for (int i = 0; i < 5 && !st->stop.load(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    if (st->stop.load()) break;
    if (st->posted.load()) continue;
    Snapshot cur = scan(*st);
    json::Value changes = json::Value::array();
    size_t n = 0;
    for (const auto &kv : cur.entries) {
      auto it = prev.entries.find(kv.first);
      const char *kind = it == prev.entries.end() ? "create" : it->second != kv.second ? "modify" : nullptr;
      if (kind && n++ < 1000) {
        json::Value c = json::Value::object();
        c.set("path", json::Value::string(kv.first));
        c.set("kind", json::Value::string(kind));
        changes.push(std::move(c));
      }
    }
    for (const auto &kv : prev.entries)
      if (!cur.entries.count(kv.first) && n++ < 1000) {
        json::Value c = json::Value::object();
        c.set("path", json::Value::string(kv.first));
        c.set("kind", json::Value::string("remove"));
        changes.push(std::move(c));
      }
    prev = std::move(cur);
    st->posted = true;
    // Not posted (the registry is gone or the queue refused): stop the watch.
    if (!safety::post_to_owner(link, Runtime::post_main, [st, changes = std::move(changes)](WatchRegistry &reg) {
      if (st->stop.load()) return;
      Runtime *rt = &reg.rt;
      // The grant that allowed the watch may have been revoked: stop then.
      if (!rt->check_scope(st->window, "fs:read", "fs", "path", st->path).allowed) {
        st->stop = true;
        reg.watches.erase(st->id);
        return;
      }
      json::Value allowed = json::Value::array();
      for (const auto &change : changes.items()) {
        const auto &path = change.get("path")->text();
        if (!valid_utf8_bytes(path) || !rt->check_scope(st->window, "fs:read", "fs", "path", path).allowed) continue;
        auto p = resolve_path(path);
        if (p && rt->check_scope(st->window, "fs:read", "fs", "path", *p).allowed) allowed.push(change);
      }
      if (!allowed.items().empty()) {
        json::Value payload = json::Value::object();
        payload.set("watch", json::Value::number(static_cast<int64_t>(st->id)));
        payload.set("changes", std::move(allowed));
        rt->emit(st->window, "fs.change", payload, true);
      }
      st->posted = false;
    })) break;
  }
}

}  // namespace

void register_fs(Runtime &rt, StdContext &) {
  rt.register_op("fs.readTextFile", {}, [&rt](Request &r) {
    auto p = checked(rt, r, "path", "fs:read");
    if (!p) return;
    run_io(rt, r, [p = *p] {
      File f;
      if (int e = open_file(p, false, false, false, f)) return io_error("open", e);
      std::string s;
      if (int e = read_fd(f.fd, s, kMaxText + 1, 0)) return io_error("read", e);
      if (s.size() > kMaxText) return Result::error(code::kLimit, "the file is larger than 16 MiB; use fs.readFile");
      if (!valid_utf8_bytes(s)) return Result::error(code::kInvalidArgument, "the file is not UTF-8 text; use fs.readFile");
      return Result::ok(json::Value::string(std::move(s)));
    });
  });
  rt.register_op("fs.readFile", {}, [&rt](Request &r) {
    auto p = checked(rt, r, "path", "fs:read");
    if (!p) return;
    const json::Value *o = r.args.get("offset");
    const json::Value *l = r.args.get("length");
    uint64_t offset = o ? static_cast<uint64_t>(o->as_int().value_or(0)) : 0;
    bool bounded = l != nullptr;
    size_t want = bounded ? static_cast<size_t>(l->as_int().value_or(0)) : kMaxRead + 1;
    run_io(rt, r, [p = *p, offset, want, bounded] {
      File f;
      if (int e = open_file(p, false, false, false, f)) return io_error("open", e);
      std::string s;
      if (int e = read_fd(f.fd, s, want, offset)) return io_error("read", e);
      if (!bounded && s.size() > kMaxRead)
        return Result::error(code::kLimit, "the file is larger than 256 MiB; read it in parts");
      return Result::binary(std::move(s));
    });
  });
  auto write_op = [&rt](Request &r, std::string data) {
    auto p = checked(rt, r, "path", "fs:write");
    if (!p) return;
    bool append = flag(r, "append"), create_new = flag(r, "createNew");
    run_io(rt, r, [p = *p, data = std::move(data), append, create_new] {
      File f;
      if (int e = open_file(p, true, append, create_new, f)) return io_error("open", e);
      if (int e = write_fd(f.fd, data)) return io_error("write", e);
      return Result::ok();
    });
  };
  rt.register_op("fs.writeTextFile", {}, [write_op](Request &r) { write_op(r, r.args.get("contents")->text()); });
  rt.register_op("fs.writeFile", {}, [write_op](Request &r) { write_op(r, std::string(r.body)); });
  rt.register_op("fs.stat", {}, [&rt](Request &r) {
    auto p = checked(rt, r, "path", "fs:read");
    if (!p) return;
    run_io(rt, r, [p = *p] {
#if !defined(_WIN32)
      struct stat st;
      if (int e = stat_at(fs::u8path(p), st)) return io_error("stat", e);
      json::Value o = json::Value::object();
      o.set("type", json::Value::string(S_ISREG(st.st_mode) ? "file" : S_ISDIR(st.st_mode) ? "dir" :
                                        S_ISLNK(st.st_mode) ? "symlink" : "other"));
      o.set("size", json::Value::number(S_ISREG(st.st_mode) ? static_cast<int64_t>(st.st_size) : 0));
#if defined(__APPLE__)
      const auto &mt = st.st_mtimespec;
#else
      const auto &mt = st.st_mtim;
#endif
      o.set("mtimeMs", json::Value::number(static_cast<int64_t>(mt.tv_sec) * 1000 + mt.tv_nsec / 1000000));
      o.set("readonly", json::Value::boolean((st.st_mode & S_IWUSR) == 0));
#else
      std::error_code ec;
      fs::path path = fs::u8path(p);
      fs::file_status st = fs::symlink_status(path, ec);
      if (ec || st.type() == fs::file_type::not_found) return io_error("stat", ec ? errno_of(ec) : ENOENT);
      json::Value o = json::Value::object();
      o.set("type", json::Value::string(type_name(st.type())));
      uintmax_t size = st.type() == fs::file_type::regular ? fs::file_size(path, ec) : 0;
      o.set("size", json::Value::number(static_cast<int64_t>(ec ? 0 : size)));
      o.set("mtimeMs", json::Value::number(mtime_ms(path)));
      bool ro = (st.permissions() & fs::perms::owner_write) == fs::perms::none;
      o.set("readonly", json::Value::boolean(ro));
#endif
      return Result::ok(std::move(o));
    });
  });
  rt.register_op("fs.exists", {}, [&rt](Request &r) {
    auto p = checked(rt, r, "path", "fs:read");
    if (!p) return;
#if !defined(_WIN32)
    struct stat st;
    bool exists = stat_at(fs::u8path(*p), st) == 0;
#else
    std::error_code ec;
    bool exists = fs::exists(fs::symlink_status(fs::u8path(*p), ec));
#endif
    r.responder.respond(Result::ok(json::Value::boolean(exists)));
  });
  rt.register_op("fs.readDir", {}, [&rt](Request &r) {
    auto p = checked(rt, r, "path", "fs:read");
    if (!p) return;
    run_io(rt, r, [p = *p] {
      std::error_code ec;
      fs::path path = fs::u8path(p);
#if defined(__linux__)
      File dir;
      if (int e = open_dir(path, dir)) return io_error("readDir", e);
      path = fs::path("/proc/self/fd") / std::to_string(dir.fd);
#endif
      fs::directory_iterator it(path, ec), end;
      if (ec) return io_error("readDir", errno_of(ec));
      json::Value a = json::Value::array();
      size_t n = 0;
      for (; it != end; it.increment(ec)) {
        if (ec) return io_error("readDir", errno_of(ec));
        if (++n > kMaxDirEntries) return Result::error(code::kLimit, "more than 65536 entries");
        std::error_code e2;
        fs::file_status st = it->symlink_status(e2);
        json::Value o = json::Value::object();
        o.set("name", json::Value::string(it->path().filename().u8string()));
        o.set("type", json::Value::string(type_name(st.type())));
#if defined(__linux__)
        struct stat meta;
        uintmax_t size = ::fstatat(dir.fd, it->path().filename().c_str(), &meta, AT_SYMLINK_NOFOLLOW) == 0 &&
                                 S_ISREG(meta.st_mode) ? static_cast<uintmax_t>(meta.st_size) : 0;
#else
        uintmax_t size = st.type() == fs::file_type::regular ? it->file_size(e2) : 0;
#endif
        o.set("size", json::Value::number(static_cast<int64_t>(e2 ? 0 : size)));
        a.push(std::move(o));
      }
      return Result::ok(std::move(a));
    });
  });
  rt.register_op("fs.mkdir", {}, [&rt](Request &r) {
    auto p = checked(rt, r, "path", "fs:write");
    if (!p) return;
    bool rec = flag(r, "recursive");
    fs::path first = fs::u8path(*p);
    while (rec && first != first.root_path()) {
      auto parent = first.parent_path();
      if (!rt.check_scope(r.window_id, "fs:write", "fs", "path", parent.u8string()).allowed) break;
      first = std::move(parent);
    }
    run_io(rt, r, [p = *p, rec, first] {
      std::error_code ec;
      fs::path path = fs::u8path(p);
#if !defined(_WIN32)
      File parent;
      if (rec) {
        if (int e = open_dir(path, parent, true, first)) return io_error("mkdir", e);
      } else {
        if (int e = open_dir(path.parent_path(), parent)) return io_error("mkdir", e);
        if (::mkdirat(parent.fd, path.filename().c_str(), 0777) != 0) return io_error("mkdir", errno);
      }
#else
      if (rec) {
        // As on POSIX: create `first` and below only; the folders above it
        // are outside fs:write and must exist already.
        if (first != first.root_path() && !fs::is_directory(first.parent_path(), ec))
          return io_error("mkdir", EACCES);
        fs::create_directories(path, ec);
      } else if (!fs::create_directory(path, ec) && !ec) {
        return io_error("mkdir", EEXIST);
      }
      if (ec) return io_error("mkdir", errno_of(ec));
#endif
      return Result::ok();
    });
  });
  rt.register_op("fs.remove", {}, [&rt](Request &r) {
    auto p = checked(rt, r, "path", "fs:write");
    if (!p) return;
    bool rec = flag(r, "recursive");
    if (rec) {
      for (auto path : {std::string_view(r.args.get("path")->text()), std::string_view(*p)}) {
        auto tree = rt.check_scope(r.window_id, "fs:write", "fs", "path", path, true);
        if (!tree.allowed) return r.responder.respond(rt.denied(tree));
      }
    }
    run_io(rt, r, [p = *p, rec] {
      std::error_code ec;
      fs::path path = fs::u8path(p);
#if defined(__linux__)
      File parent;
      if (path.filename().empty()) return io_error("remove", EBUSY);
      if (int e = open_dir(path.parent_path(), parent)) return io_error("remove", e);
      path = fs::path("/proc/self/fd") / std::to_string(parent.fd) / path.filename();
#endif
      if (!fs::exists(fs::symlink_status(path, ec))) return io_error("remove", ENOENT);
      // remove_all does not follow symlinks; it removes the link itself.
      if (rec) fs::remove_all(path, ec);
      else fs::remove(path, ec);
      if (ec) return io_error("remove", errno_of(ec));
      return Result::ok();
    });
  });
  rt.register_op("fs.rename", {}, [&rt](Request &r) {
    auto from = checked(rt, r, "from", "fs:write");
    if (!from) return;
    auto to = checked(rt, r, "to", "fs:write");
    if (!to) return;
    auto covers = [&](const std::string &path) {
      return rt.check_scope(r.window_id, "fs:write", "fs", "path", path, true).allowed;
    };
    bool tree = covers(*from) && covers(*to) && covers(r.args.get("from")->text()) && covers(r.args.get("to")->text());
    run_io(rt, r, [from = *from, to = *to, tree] {
#if !defined(_WIN32)
      fs::path src = fs::u8path(from), dst = fs::u8path(to);
      File a, b;
      if (int e = open_dir(src.parent_path(), a)) return io_error("rename", e);
      if (int e = open_dir(dst.parent_path(), b)) return io_error("rename", e);
      struct stat st;
      if (!tree && ::fstatat(a.fd, src.filename().c_str(), &st, AT_SYMLINK_NOFOLLOW)) return io_error("rename", errno);
      if (!tree && S_ISDIR(st.st_mode))
        return Result::error(code::kPermissionDenied, "directory rename requires write access to both trees");
      if (::renameat(a.fd, src.filename().c_str(), b.fd, dst.filename().c_str())) return io_error("rename", errno);
#else
      std::error_code ec;
      if (!tree && fs::is_directory(fs::u8path(from), ec))
        return Result::error(code::kPermissionDenied, "directory rename requires write access to both trees");
      fs::rename(fs::u8path(from), fs::u8path(to), ec);
      if (ec) return io_error("rename", errno_of(ec));
#endif
      return Result::ok();
    });
  });
  rt.register_op("fs.copyFile", {}, [&rt](Request &r) {
    auto to = checked(rt, r, "to", "fs:write");
    if (!to) return;
    auto from = checked(rt, r, "from", "fs:read");
    if (!from) return;
    bool overwrite = flag(r, "overwrite");
    run_io(rt, r, [from = *from, to = *to, overwrite] {
      File in, out;
      if (int e = open_file(from, false, false, false, in)) return io_error("open", e);
      if (int e = open_file(to, true, false, !overwrite, out, in.fd)) return io_error("create", e);
      std::string buf;
      for (;;) {
        buf.clear();
        if (int e = read_fd(in.fd, buf, 1u << 20, 0)) return io_error("read", e);
        if (buf.empty()) break;
        if (int e = write_fd(out.fd, buf)) return io_error("write", e);
      }
      return Result::ok();
    });
  });

  auto reg = std::make_shared<WatchRegistry>(rt);
  rt.register_op("fs.watch", {}, [&rt, reg](Request &r) {
    auto p = checked(rt, r, "path", "fs:read");
    if (!p) return;
    size_t mine = 0;
    for (const auto &kv : reg->watches) mine += kv.second->window == r.window_id;
    if (mine >= kMaxWatchesPerWindow) {
      r.responder.respond(Result::error(code::kLimit, "at most 64 watches per window"));
      return;
    }
    auto st = std::make_shared<WatchState>();
    st->id = reg->next++;
    st->window = r.window_id;
    st->path = *p;
    st->recursive = flag(r, "recursive");
    reg->watches[st->id] = st;
    std::thread(watch_loop, reg->link, st, r.responder).detach();
  });
  rt.register_op("fs.unwatch", {}, [reg](Request &r) {
    auto id = r.args.get("watch")->as_int().value_or(0);
    auto it = reg->watches.find(static_cast<uint64_t>(id));
    if (it == reg->watches.end() || it->second->window != r.window_id) {
      r.responder.respond(Result::error(code::kNotFound, "no such watch in this window"));
      return;
    }
    it->second->stop = true;
    reg->watches.erase(it);
    r.responder.respond(Result::ok());
  });
  rt.on_window_closed([reg](uint64_t window) {
    for (auto it = reg->watches.begin(); it != reg->watches.end();) {
      if (it->second->window == window) {
        it->second->stop = true;
        it = reg->watches.erase(it);
      } else {
        ++it;
      }
    }
  });
}

// ---- store ----

namespace {

struct Store {
  std::map<std::string, json::Value> values;
  bool loaded = false;
};

bool store_name_ok(const std::string &s) {
  if (s.empty() || s.size() > 64) return false;
  for (char c : s)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
      return false;
  return true;
}

}  // namespace

void register_store(Runtime &rt, StdContext &ctx) {
  struct State {
    std::string dir;
    std::map<std::string, Store> stores;
  };
  auto st = std::make_shared<State>();
  st->dir = ctx.dirs.app_data.empty() ? std::string() : (fs::u8path(ctx.dirs.app_data) / "store").u8string();

  // Returns the store or responds with an error.
  auto open = [st](Request &r) -> Store * {
    const json::Value *n = r.args.get("store");
    std::string name = n ? n->text() : "default";
    if (!store_name_ok(name)) {
      r.responder.respond(Result::error(code::kInvalidArgument, "store: 1-64 characters of [A-Za-z0-9_-]"));
      return nullptr;
    }
    if (st->dir.empty()) {
      r.responder.respond(Result::error(code::kUnsupported, "the platform reports no app data directory"));
      return nullptr;
    }
    // Every mutation is saved synchronously, so evicting a clean entry is safe.
    if (!st->stores.count(name) && st->stores.size() >= 8) st->stores.erase(st->stores.begin());
    Store &s = st->stores[name];
    if (s.loaded) return &s;
    File in;
    int e = open_file((fs::u8path(st->dir) / (name + ".json")).u8string(), false, false, false, in);
    if (e && e != ENOENT) {
      st->stores.erase(name);
      r.responder.respond(io_error("store open", e));
      return nullptr;
    }
    if (!e) {
      std::string text;
      json::Limits lim;
      lim.max_bytes = 8u << 20;
      e = read_fd(in.fd, text, lim.max_bytes + 1, 0);
      if (e || text.size() > lim.max_bytes) {
        st->stores.erase(name);
        r.responder.respond(e ? io_error("store read", e) : Result::error(code::kLimit, "store exceeds 8 MiB"));
        return nullptr;
      }
      auto pr = json::parse(text, lim);
      if (!pr.ok() || !pr.value.is_object()) {
        r.responder.respond(Result::error(code::kIo, "store \"" + name + "\" is damaged"));
        st->stores.erase(name);
        return nullptr;
      }
      for (const auto &kv : pr.value.fields()) s.values[kv.first] = kv.second;
    }
    s.loaded = true;
    return &s;
  };
  // Writes the store atomically: a temporary file, then rename.
  auto save = [st](Request &r, Store &s) {
    const json::Value *n = r.args.get("store");
    std::string name = n ? n->text() : "default";
    json::Value o = json::Value::object();
    for (const auto &kv : s.values) o.set(kv.first, kv.second);
    std::string text = json::write(o);
    if (text.size() > (8u << 20)) return Result::error(code::kLimit, "a store holds at most 8 MiB");
    std::error_code ec;
#if defined(__linux__)
    File dir;
    if (int e = open_dir(fs::u8path(st->dir), dir, true)) return io_error("store directory", e);
    std::string pattern = "/proc/self/fd/" + std::to_string(dir.fd) + "/.store-XXXXXX";
    File out;
    out.fd = ::mkostemp(pattern.data(), O_CLOEXEC);
    if (out.fd < 0) return io_error("store create", errno);
    int error = write_fd(out.fd, text);
    if (::close(out.fd) != 0 && !error) error = errno;
    out.fd = -1;
    if (!error && ::renameat(dir.fd, fs::path(pattern).filename().c_str(), dir.fd, (name + ".json").c_str()))
      error = errno;
    if (error) {
      ::unlinkat(dir.fd, fs::path(pattern).filename().c_str(), 0);
      return io_error("store save", error);
    }
#else
    fs::create_directories(fs::u8path(st->dir), ec);
    fs::path final_path = fs::u8path(st->dir) / (name + ".json");
    fs::path tmp = final_path;
    tmp += ".tmp";
    {
      File out;
      if (int e = open_file(tmp.u8string(), true, false, true, out)) return io_error("store create", e);
      if (int e = write_fd(out.fd, text)) {
        fs::remove(tmp, ec);
        return io_error("store write", e);
      }
    }
    fs::rename(tmp, final_path, ec);
    if (ec) return io_error("store rename", errno_of(ec));
#endif
    return Result::ok();
  };

  rt.register_op("store.get", {}, [open](Request &r) {
    Store *s = open(r);
    if (!s) return;
    auto it = s->values.find(r.args.get("key")->text());
    r.responder.respond(Result::ok(it == s->values.end() ? json::Value() : it->second));
  });
  rt.register_op("store.set", {}, [open, save](Request &r) {
    Store *s = open(r);
    if (!s) return;
    const std::string &k = r.args.get("key")->text();
    std::optional<json::Value> old;
    if (auto it = s->values.find(k); it != s->values.end()) old = it->second;
    s->values[k] = *r.args.get("value");
    Result res = save(r, *s);
    if (res.is_error()) {  // keep memory and disk in step
      if (old) s->values[k] = *old;
      else s->values.erase(k);
    }
    r.responder.respond(std::move(res));
  });
  rt.register_op("store.delete", {}, [open, save](Request &r) {
    Store *s = open(r);
    if (!s) return;
    auto it = s->values.find(r.args.get("key")->text());
    if (it == s->values.end()) {
      r.responder.respond(Result::ok(json::Value::boolean(false)));
      return;
    }
    json::Value old = it->second;
    std::string key = it->first;
    s->values.erase(it);
    Result res = save(r, *s);
    if (res.is_error()) {
      s->values[key] = old;
      r.responder.respond(std::move(res));
      return;
    }
    r.responder.respond(Result::ok(json::Value::boolean(true)));
  });
  rt.register_op("store.keys", {}, [open](Request &r) {
    Store *s = open(r);
    if (!s) return;
    json::Value a = json::Value::array();
    for (const auto &kv : s->values) a.push(json::Value::string(kv.first));
    r.responder.respond(Result::ok(std::move(a)));
  });
  rt.register_op("store.clear", {}, [open, save](Request &r) {
    Store *s = open(r);
    if (!s) return;
    auto old = std::move(s->values);
    s->values.clear();
    Result res = save(r, *s);
    if (res.is_error()) s->values = std::move(old);
    r.responder.respond(std::move(res));
  });
}

// ---- log ----

void register_log(Runtime &rt, StdContext &ctx) {
  struct State {
    std::string file;
    std::mutex mu;
  };
  auto st = std::make_shared<State>();
  if (!ctx.dirs.app_log.empty()) st->file = (fs::u8path(ctx.dirs.app_log) / "app.log").u8string();
  rt.register_op("log.write", {}, [&rt, st](Request &r) {
    const json::Value *fields = r.args.get("fields");
    if (fields && !fields->is_object()) {
      r.responder.respond(Result::error(code::kInvalidArgument, "params.fields: expected an object"));
      return;
    }
    auto now = std::chrono::system_clock::now();
    std::time_t t = std::chrono::system_clock::to_time_t(now);
    int ms = static_cast<int>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000);
    std::tm tm{};
#if defined(_WIN32)
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    char ts[64];
    std::snprintf(ts, sizeof ts, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec, ms);
    json::Value o = json::Value::object();
    o.set("ts", json::Value::string(ts));
    o.set("level", *r.args.get("level"));
    o.set("message", *r.args.get("message"));
    if (auto info = rt.window_info(r.window_id)) o.set("window", json::Value::string(info->label));
    if (fields) o.set("fields", *fields);
    std::string line = json::write(o) + "\n";
    if (line.size() > (1u << 20)) {
      r.responder.respond(Result::error(code::kLimit, "a log record holds at most 1 MiB"));
      return;
    }
    std::fwrite(line.data(), 1, line.size(), stderr);
    if (st->file.empty()) {
      r.responder.respond(Result::ok());
      return;
    }
    Responder resp = r.responder;
    bool queued = rt.submit([st, line, resp] {
      std::lock_guard<std::mutex> lock(st->mu);
      std::error_code ec;
      fs::path p = fs::u8path(st->file);
      fs::create_directories(p.parent_path(), ec);
      if (fs::file_size(p, ec) + line.size() > (4u << 20) && !ec) {
        fs::path old = p;
        old += ".1";
        fs::rename(p, old, ec);
      }
      File f;
      if (int e = open_file(st->file, true, true, false, f)) return resp.respond(io_error("log open", e));
      if (int e = write_fd(f.fd, line)) return resp.respond(io_error("log write", e));
      resp.respond(Result::ok());
    });
    if (!queued) r.responder.respond(Result::error(code::kBusy, "the task queue is full"));
  });
}

}  // namespace tureen::mod
