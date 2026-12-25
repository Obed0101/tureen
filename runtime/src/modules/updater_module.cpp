// updater module: signed updates of a packaged app (modules.updater).
//
// The endpoint serves an update manifest (JSON) and its minisign signature
// at <endpoint>.minisig. The signature is verified with the keys in
// modules.updater.pubkeys (cli/src/minisign.cpp, Ed25519 from OpenSSL; no
// cryptography is implemented here). The manifest must name this app id
// and target and a version newer than the running one (no downgrades).
// Downloads are re-verified on disk before publishing a trial slot.
// The packaged launcher selects it only after a first-start health check.
//
// "{target}" in the endpoint becomes this build's target (linux-x64,
// windows-x64, macos-arm64, ...); `tureen publish` writes one manifest per
// target.
//
// Manifest: {"name": "<app id>", "version": "1.2.0", "target": "linux-x64",
//            "notes": "...", "files": [{"path": "app.tpak", "size": 123,
//            "blake3": "<64 hex>", "url": "app-1.2.0.tpak"}]}
// "path" is a file name in the app directory; "url" is absolute (https) or
// relative to the endpoint.
//
// Linux, Windows and macOS, when the runtime is built with OpenSSL and BLAKE3
// (TUREEN_HAVE_UPDATER); otherwise the operations return E_UNSUPPORTED.
#include "std_modules.h"

#if defined(TUREEN_HAVE_UPDATER)
#include <blake3.h>
#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <memory>
#include <random>
#include <regex>
#include <set>

#include "../safety/callback_context.h"
#include "minisign.h"
#include "tureen/pal_modules.h"
#include "update_slots.h"
#endif

namespace tureen::mod {

#if !defined(TUREEN_HAVE_UPDATER)

void register_updater(Runtime &rt, StdContext &) {
  for (const char *op : {"updater.check", "updater.install", "updater.installChecked"})
    rt.register_op(op, {}, [](Request &r) {
      r.responder.respond(Result::error(code::kUnsupported, "this runtime is built without the updater"));
    });
}

#else

namespace fs = std::filesystem;
namespace ms = tureen::cli::minisign;

namespace {

constexpr size_t kMaxManifest = 1u << 20;
constexpr size_t kMaxFile = 512u << 20;

const char *current_target() { return update::target(); }

struct Version {
  std::vector<std::string> core, pre;
};

bool numeric(const std::string &s) { return s.find_first_not_of("0123456789") == s.npos; }

std::optional<Version> version(const std::string &v) {
  if (v.empty() || v.size() > 64) return std::nullopt;
  static const std::regex syntax(
      R"(^([0-9]+\.[0-9]+\.[0-9]+)(?:-([a-zA-Z0-9-]+(?:\.[a-zA-Z0-9-]+)*))?(?:\+[a-zA-Z0-9-]+(?:\.[a-zA-Z0-9-]+)*)?$)");
  std::smatch m;
  if (!std::regex_match(v, m, syntax)) return std::nullopt;
  Version result;
  for (int i : {1, 2}) {
    std::string part = m[i].str();
    for (size_t pos = 0; pos < part.size();) {
      size_t dot = part.find('.', pos);
      std::string id = part.substr(pos, dot - pos);
      if (id.size() > 1 && id[0] == '0' && numeric(id)) return std::nullopt;
      (i == 1 ? result.core : result.pre).push_back(std::move(id));
      if (dot == part.npos) break;
      pos = dot + 1;
    }
  }
  return result;
}

int compare_ids(const std::vector<std::string> &a, const std::vector<std::string> &b) {
  for (size_t i = 0; i < (std::min)(a.size(), b.size()); ++i) {
    if (a[i] == b[i]) continue;
    bool x = numeric(a[i]), y = numeric(b[i]);
    if (x != y) return x ? -1 : 1;
    if (x && a[i].size() != b[i].size()) return a[i].size() < b[i].size() ? -1 : 1;
    return a[i] < b[i] ? -1 : 1;
  }
  return a.size() == b.size() ? 0 : a.size() < b.size() ? -1 : 1;
}

bool newer(const Version &a, const Version &b) {
  int c = compare_ids(a.core, b.core);
  if (c) return c > 0;
  if (a.pre.empty() != b.pre.empty()) return a.pre.empty();
  return compare_ids(a.pre, b.pre) > 0;
}

std::string blake3_hex(std::string_view data) {
  blake3_hasher h;
  blake3_hasher_init(&h);
  blake3_hasher_update(&h, data.data(), data.size());
  std::array<uint8_t, BLAKE3_OUT_LEN> out;
  blake3_hasher_finalize(&h, out.data(), out.size());
  return ms::hex(std::string(out.begin(), out.end()));
}

struct FileEntry {
  std::string path, blake3, url;
  uint64_t size = 0;
};

struct Update {
  std::string version, notes, manifest_id;
  int64_t total = 0, verified = 0;
  std::vector<FileEntry> files;
};

// modules.updater.endpoint with every "{target}" replaced by this build's
// target, so that one app configuration serves every platform.
std::string endpoint_url(const StdContext &ctx) {
  std::string e = ctx.config.updater_endpoint;
  const std::string key = "{target}";
  for (size_t at = e.find(key); at != std::string::npos; at = e.find(key, at))
    e.replace(at, key.size(), current_target());
  return e;
}

std::string join(const std::string &base, const std::string &rel) {
  if (rel.rfind("https://", 0) == 0 || rel.rfind("http://", 0) == 0) return rel;
  return base.substr(0, base.rfind('/') + 1) + rel;
}

// Same origin as the endpoint, or https.
bool url_allowed(const std::string &endpoint, const std::string &url) {
  if (url.rfind("https://", 0) == 0) return true;
  size_t e = endpoint.find('/', 8), u = url.find('/', 8);
  return endpoint.substr(0, e) == url.substr(0, u);
}

std::optional<Update> parse_update(const std::string &text, const StdContext &ctx, std::string &error) {
  json::Limits lim;
  lim.max_bytes = kMaxManifest;
  auto pr = json::parse(text, lim);
  if (!pr.ok() || !pr.value.is_object()) {
    error = "the update manifest is not a JSON object";
    return std::nullopt;
  }
  const json::Value &m = pr.value;
  auto s = [&](const char *k) -> std::string {
    const json::Value *v = m.get(k);
    return v && v->is_string() ? v->text() : std::string();
  };
  if (s("name") != ctx.app.id) {
    error = "the update manifest is for another app";
    return std::nullopt;
  }
  if (s("target") != current_target()) {
    error = "the update manifest is for another target";
    return std::nullopt;
  }
  Update u;
  u.version = s("version");
  u.notes = s("notes");
  auto candidate = version(u.version), running = version(ctx.app.version);
  if (!candidate || !running) {
    error = "cannot compare invalid app or update version";
    return std::nullopt;
  }
  const json::Value *files = m.get("files");
  if (!files || !files->is_array() || files->items().empty() || files->items().size() > 64) {
    error = "the update manifest needs 1 to 64 files";
    return std::nullopt;
  }
  std::set<std::string> names;
  for (const auto &f : files->items()) {
    FileEntry e;
    const json::Value *p = f.get("path"), *h = f.get("blake3"), *url = f.get("url"), *sz = f.get("size");
    const auto bytes = sz ? sz->as_int() : std::nullopt;
    if (!p || !p->is_string() || !h || !h->is_string() || !url || !url->is_string() || !bytes) {
      error = "an update file needs path, size, blake3 and url";
      return std::nullopt;
    }
    e.path = p->text();
    e.blake3 = h->text();
    e.url = url->text();
    int64_t size = *bytes;
    bool name_ok = !e.path.empty() && e.path.size() <= 255 && e.path[0] != '.';
    for (char c : e.path)
      name_ok = name_ok && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
                            c == '-' || c == '_');
    if (!name_ok || !names.insert(e.path).second || e.blake3.size() != 64 ||
        e.blake3.find_first_not_of("0123456789abcdef") != std::string::npos ||
        size < 0 || static_cast<uint64_t>(size) > kMaxFile) {
      error = "invalid update file entry \"" + e.path + "\"";
      return std::nullopt;
    }
    e.size = static_cast<uint64_t>(size);
    u.total += size;  // At most 64 files of 512 MiB each.
    u.files.push_back(std::move(e));
  }
  if (!newer(*candidate, *running)) u.files.clear();
  return u;
}

using Fetched = std::function<void(bool ok, std::string body, std::string error)>;

void fetch(const std::string &url, size_t max, Responder resp, Fetched cb) {
  tureen_http_request req{};
  req.method = "GET";
  req.url = url.c_str();
  req.timeout_ms = 120000;
  req.max_bytes = max;
  struct Download {
    Fetched done;
    size_t limit;
  };
  auto holder = safety::callback::park(Download{cb, max});
  if (!holder.valid()) return cb(false, {}, "HTTP is not available");
  uint64_t h = tureen_pal_http_request(
      &req,
      [](void *c, tureen_status st, int status, const char *, const uint8_t *body, size_t len, const char *) {
        auto call = safety::callback::unpark<Download>(c);
        if (!call) return;
        if (st != TUREEN_OK) return call->done(false, {}, "download failed");
        if (status != 200) return call->done(false, {}, "HTTP status " + std::to_string(status));
        if (len > call->limit) return call->done(false, {}, "download failed");
        auto bytes = abi_bytes(body, len);
        if (!bytes) return call->done(false, {}, "download failed");
        call->done(true, std::string(*bytes), {});
      },
      holder.to_context());
  if (!h) {
    auto call = safety::callback::unpark<Download>(holder.to_context());
    if (call) call->done(false, {}, "HTTP is not available");
  } else resp.on_cancel([h] { tureen_pal_http_cancel(h); });
}

// Fetches and verifies the manifest; calls done on the main thread.
// On failure `code` says why: E_NETWORK (download), E_SIGNATURE (signature)
// or E_INVALID_ARGUMENT (a signed but unusable manifest).
void check(StdContext &ctx, Responder resp, std::function<void(std::optional<Update>, const char *code, std::string)> done) {
  const std::string endpoint = endpoint_url(ctx);
  if (endpoint.empty()) return done(std::nullopt, code::kUnsupported, "modules.updater.endpoint is not set");
  fetch(endpoint, kMaxManifest, resp, [&ctx, endpoint, resp, done](bool ok, std::string manifest, std::string err) {
    if (resp.cancelled()) return done(std::nullopt, code::kCancelled, "cancelled");
    if (!ok) return done(std::nullopt, code::kNetwork, "manifest: " + err);
    fetch(endpoint + ".minisig", 4096, resp,
          [&ctx, manifest = std::move(manifest), resp, done](bool ok2, std::string sig, std::string err2) {
            if (resp.cancelled()) return done(std::nullopt, code::kCancelled, "cancelled");
            if (!ok2) return done(std::nullopt, code::kNetwork, "signature: " + err2);
            std::vector<ms::PublicKey> keys;
            for (const auto &k : ctx.config.updater_pubkeys)
              if (auto pk = ms::parse_public_key(k)) keys.push_back(*pk);
            if (keys.empty()) return done(std::nullopt, code::kSignature, "modules.updater.pubkeys holds no valid key");
            ms::Result v = ms::verify(manifest, sig, keys);
            if (!v.ok) return done(std::nullopt, code::kSignature, "the update manifest signature is invalid: " + v.error);
            std::string error;
            auto u = parse_update(manifest, ctx, error);
            if (u) u->manifest_id = blake3_hex(manifest);
            done(u, code::kInvalidArgument, error);
          });
  });
}

struct Stage {
  explicit Stage(const fs::path &base) : lock(base) {}
  update::Lock lock;
  fs::path path;
  ~Stage() {
    std::error_code ec;
    if (!path.empty()) fs::remove_all(path, ec);
  }
};

// Reads a staged file without following links. False: missing, not a
// regular file, or larger than `max`.
bool read_staged(const fs::path &path, uint64_t max, std::string &out) {
  out.clear();
  std::array<char, 65536> buf;
#if defined(_WIN32)
  HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                         FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  FILE_ATTRIBUTE_TAG_INFO tag{};
  LARGE_INTEGER size{};
  bool ok = GetFileInformationByHandleEx(h, FileAttributeTagInfo, &tag, sizeof tag) &&
            !(tag.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) &&
            GetFileType(h) == FILE_TYPE_DISK && GetFileSizeEx(h, &size) && size.QuadPart >= 0 &&
            static_cast<uint64_t>(size.QuadPart) <= max;
  while (ok) {
    DWORD n = 0;
    if (!ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &n, nullptr)) ok = false;
    else if (n == 0) break;
    else if (n > max - out.size()) ok = false;
    else out.append(buf.data(), n);
  }
  CloseHandle(h);
  return ok;
#else
  int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) return false;
  struct stat st;
  bool ok = ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 0 &&
            static_cast<uint64_t>(st.st_size) <= max;
  while (ok) {
    ssize_t n = ::read(fd, buf.data(), buf.size());
    if (n == 0) break;
    if (n < 0 && errno == EINTR) continue;
    if (n < 0 || static_cast<size_t>(n) > max - out.size()) { ok = false; break; }
    out.append(buf.data(), static_cast<size_t>(n));
  }
  ::close(fd);
  return ok;
#endif
}

bool staged_matches(const fs::path &path, const FileEntry &f) {
  std::string data;
  return read_staged(path, f.size, data) && data.size() == f.size && blake3_hex(data) == f.blake3;
}

// A new, empty staging directory next to the slots (owner only on POSIX).
bool make_stage(const fs::path &base, fs::path &out) {
#if defined(_WIN32)
  std::random_device rd;
  static const char *chars = "abcdefghijklmnopqrstuvwxyz0123456789";
  for (int attempt = 0; attempt < 100; ++attempt) {
    std::string name = ".tureen-update-";
    for (int i = 0; i < 6; ++i) name += chars[rd() % 36];
    std::error_code ec;
    if (fs::create_directory(base / name, ec)) {
      out = base / name;
      return true;
    }
    if (ec) return false;
  }
  return false;
#else
  std::string pattern = (base / ".tureen-update-XXXXXX").string();
  if (!mkdtemp(pattern.data())) return false;
  out = pattern;
  return true;
#endif
}

bool write_new_file(const fs::path &path, const std::string &body) {
  // A buffered write may fail only at close. Preserve that error as well.
  bool closed = false;
  auto close = [&closed](FILE *file) {
    // SAFETY: the unique_ptr transfers its sole FILE ownership to fclose.
    // The captured status outlives the deleter, including on early returns.
    TUREEN_UNSAFE_BEGIN("close an exclusively owned C file stream");
    closed = std::fclose(file) == 0;
    TUREEN_UNSAFE_END();
  };
  using File = std::unique_ptr<FILE, decltype(close)>;
#if defined(_WIN32)
  File out(_wfopen(path.c_str(), L"wbx"), close);
#else
  File out(std::fopen(path.c_str(), "wbx"), close);
#endif
  if (!out || std::fwrite(body.data(), 1, body.size(), out.get()) != body.size()) return false;
  out.reset();
  return closed;
}

}  // namespace

bool valid_update_manifest(const std::string &text, const StdContext &ctx) {
  std::string error;
  return parse_update(text, ctx, error).has_value();
}

void register_updater(Runtime &rt, StdContext &ctx) {
  auto installed = std::make_shared<std::optional<Version>>();
  rt.register_op("updater.check", OpOptions{false, 120000}, [&ctx, installed](Request &r) {
    Responder resp = r.responder;
    check(ctx, resp, [resp, installed, current = ctx.app.version](std::optional<Update> u, const char *why, std::string err) {
      if (!u) return resp.respond(Result::error(why, err));
      if (*installed && !newer(*version(u->version), **installed)) u->files.clear();
      json::Value o = json::Value::object();
      o.set("available", json::Value::boolean(!u->files.empty()));
      o.set("version", json::Value::string(u->files.empty() ? "" : u->version));
      o.set("notes", json::Value::string(u->files.empty() ? "" : u->notes));
      o.set("currentVersion", json::Value::string(current));
      o.set("manifestId", json::Value::string(u->files.empty() ? "" : u->manifest_id));
      o.set("totalBytes", json::Value::number(u->files.empty() ? 0 : u->total));
      resp.respond(Result::ok(std::move(o)));
    });
  });
  auto busy = std::make_shared<bool>(false);
  auto install = [&rt, &ctx, busy, installed](Request &r, std::optional<std::string> expected) {
    if (*busy) return r.responder.respond(Result::error(code::kBusy, "an update is already being installed"));
    *busy = true;
    Responder resp = r.responder;
    Runtime *rtp = &rt;
    check(ctx, resp, [rtp, &ctx, resp, busy, installed, expected, window = r.window_id](std::optional<Update> u, const char *why, std::string err) {
      if (!u) {
        *busy = false;
        return resp.respond(Result::error(why, err));
      }
      if (expected && *expected != u->manifest_id) {
        *busy = false;
        return resp.respond(Result::error(code::kInvalidArgument, "update manifest changed; check again"));
      }
      if (u->files.empty() || (*installed && !newer(*version(u->version), **installed))) {
        *busy = false;
        return resp.respond(Result::error(code::kNotFound, "no newer version"));
      }
      if (ctx.app_dir.empty()) {
        *busy = false;
        return resp.respond(Result::error(code::kUnsupported, "not a packaged app"));
      }
      fs::path app = fs::u8path(ctx.app_dir);
      const auto base = update::root(app);
      auto stage = std::make_shared<Stage>(base);
      if (!stage->lock.held()) {
        *busy = false;
        return resp.respond(Result::error(code::kBusy, "cannot lock the app directory"));
      }
      if (!make_stage(base, stage->path)) {
        *busy = false;
        return resp.respond(Result::error(code::kIo, "cannot create the staging directory"));
      }
      auto upd = std::make_shared<Update>(std::move(*u));
      auto next = std::make_shared<std::function<void(size_t)>>();
      std::weak_ptr<std::function<void(size_t)>> wnext = next;
      *next = [rtp, &ctx, resp, busy, installed, upd, stage, app, wnext, window](size_t i) {
        auto self = wnext.lock();
        if (i == upd->files.size()) {
          bool queued = rtp->submit([resp, busy, installed, upd, stage, app, id = ctx.app.id] {
            std::string error;
            bool published = false;
            try {
              // Unlike a per-file install, the rename publishes the entire directory.
              auto count = std::distance(fs::directory_iterator(stage->path), fs::directory_iterator());
              if (static_cast<size_t>(count) != upd->files.size()) throw std::runtime_error("unexpected staged file count");
              for (const auto &f : upd->files) {
                if (resp.cancelled()) break;
                if (!staged_matches(stage->path / f.path, f)) throw std::runtime_error("staged file failed verification");
              }
              if (!resp.cancelled()) {
                update::publish(app, stage->path, id, upd->version);
                published = true;
              }
            } catch (const std::exception &e) {
              error = e.what();
            }
            Runtime::post_main([busy, installed, upd, published] {
              if (published) *installed = version(upd->version);
              *busy = false;
            });
            if (!published) {
              if (resp.cancelled()) return resp.respond(Result::error(code::kCancelled, "cancelled"));
              return resp.respond(Result::error(code::kIo, error));
            }
            json::Value o = json::Value::object();
            o.set("version", json::Value::string(upd->version));
            o.set("restartRequired", json::Value::boolean(true));
            resp.respond(Result::ok(std::move(o)));
          });
          if (!queued) {
            *busy = false;
            resp.respond(Result::error(code::kBusy, "the task queue is full"));
          }
          return;
        }
        const FileEntry &f = upd->files[i];
        const std::string endpoint = endpoint_url(ctx);
        std::string url = join(endpoint, f.url);
        if (!url_allowed(endpoint, url)) {
          *busy = false;
          return resp.respond(Result::error(code::kInvalidArgument, "update file URL is not https or same-origin"));
        }
        fetch(url, f.size + 1, resp, [self, i, resp, busy, upd, stage, rtp, window](bool ok, std::string body, std::string err) {
          if (resp.cancelled()) {
            *busy = false;
            return;
          }
          const FileEntry &fe = upd->files[i];
          if (!ok) {
            *busy = false;
            return resp.respond(Result::error(code::kNetwork, fe.path + ": " + err));
          }
          if (body.size() != fe.size || blake3_hex(body) != fe.blake3) {
            *busy = false;
            return resp.respond(Result::error(code::kInvalidArgument, fe.path + ": size or BLAKE3 hash mismatch"));
          }
          if (!write_new_file(stage->path / fe.path, body)) {
            *busy = false;
            return resp.respond(Result::error(code::kIo, fe.path + ": cannot write the staged file"));
          }
          upd->verified += static_cast<int64_t>(fe.size);
          if (window != 0) {
            auto progress = json::Value::object();
            progress.set("manifestId", json::Value::string(upd->manifest_id));
            progress.set("verifiedBytes", json::Value::number(upd->verified));
            progress.set("totalBytes", json::Value::number(upd->total));
            rtp->emit(window, "updater.progress", progress, true);
          }
          (*self)(i + 1);
        });
      };
      // Each pending download holds the chain (`self`), so it lives until
      // the last file is handed to the pool.
      (*next)(0);
    });
  };
  rt.register_op("updater.install", OpOptions{false, 3600000}, [install](Request &r) { install(r, std::nullopt); });
  rt.register_op("updater.installChecked", OpOptions{false, 3600000}, [install](Request &r) {
    install(r, r.args.get("manifestId")->text());
  });
}

#endif

}  // namespace tureen::mod
