// Reads and writes the app-global persistent grant file (ADR 0013).
#include "grant_store.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <set>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#include <random>
#endif

#include "json.h"
#include "ops.h"
#include "policy.h"

namespace fs = std::filesystem;

namespace tureen::grants {

namespace {

constexpr const char *kFilename = "grants.json";

// One entry has exactly these fields; anything else is an unknown shape.
bool parse_entry(const json::Value &v, std::string_view label, Entry &e, std::set<uint64_t> &ids,
                 std::set<std::string> &unique, std::string &why) {
  if (!v.is_object() || v.fields().size() != 5) {
    why = "an entry does not have exactly id, path, access, recursive and addedAt";
    return false;
  }
  const json::Value *id = v.get("id");
  const json::Value *path = v.get("path");
  const json::Value *access = v.get("access");
  const json::Value *recursive = v.get("recursive");
  const json::Value *added = v.get("addedAt");
  if (!id || !path || !access || !recursive || !added) {
    why = "an entry does not have exactly id, path, access, recursive and addedAt";
    return false;
  }
  auto id_value = id->is_number() ? id->as_int() : std::nullopt;
  if (!id_value || *id_value < 1 || *id_value > kMaxNumber) {
    why = "an entry id is not a positive integer";
    return false;
  }
  if (!ids.insert(static_cast<uint64_t>(*id_value)).second) {
    why = "a duplicate entry id";
    return false;
  }
  if (!path->is_string() || path->text().empty() || path->text().size() > 4096 ||
      path->text().find('\0') != std::string::npos) {
    why = "an entry path is not a valid absolute path";
    return false;
  }
  auto normalized = policy::normalize_scope_path(path->text());
  if (!normalized) {
    why = "an entry path is not a valid absolute path";
    return false;
  }
  if (!access->is_string() || (access->text() != "fs:read" && access->text() != "fs:write")) {
    why = "an entry access is not fs:read or fs:write";
    return false;
  }
  if (!recursive->is_bool()) {
    why = "an entry recursive is not a boolean";
    return false;
  }
  auto added_value = added->is_number() ? added->as_int() : std::nullopt;
  if (!added_value || *added_value < 0 || *added_value > kMaxNumber) {
    why = "an entry addedAt is not a non-negative integer";
    return false;
  }
  e.id = static_cast<uint64_t>(*id_value);
  e.label = std::string(label);
  e.permission = access->text();
  e.scope = "fs";
  e.value = *normalized;
  e.tree = recursive->as_bool();
  e.added_at = *added_value;
  // The same label, permission, path and tree is one grant. A duplicate file
  // is refused as a whole instead of trusting one of the two entries.
  std::string key = e.label + "\n" + e.permission + "\n" + (e.tree ? "1\n" : "0\n") + e.value;
  if (!unique.insert(std::move(key)).second) {
    why = "a duplicate entry";
    return false;
  }
  return true;
}

}  // namespace

bool parse(std::string_view text, std::string_view app_id, std::vector<Entry> &out, std::string &why) {
  out.clear();
  if (text.size() > kMaxBytes) {
    why = "larger than 1 MiB";
    return false;
  }
  json::Limits limits;
  limits.max_bytes = kMaxBytes;
  limits.max_depth = 8;
  auto parsed = json::parse(text, limits);
  if (!parsed.ok()) {
    why = "not valid JSON (damaged or duplicate keys)";
    return false;
  }
  const json::Value &root = parsed.value;
  if (!root.is_object()) {
    why = "the top level is not an object";
    return false;
  }
  if (root.fields().size() != 3 || !root.get("version") || !root.get("app") || !root.get("windows")) {
    why = "expected exactly a version, app and windows object";
    return false;
  }
  const json::Value *version = root.get("version");
  if (!version->is_number() || version->as_int() != 1) {
    why = "unsupported version";
    return false;
  }
  const json::Value *app = root.get("app");
  if (!app->is_string() || app->text() != app_id) {
    why = "another app id";
    return false;
  }
  const json::Value *windows = root.get("windows");
  if (!windows->is_object()) {
    why = "windows is not an object";
    return false;
  }
  std::set<uint64_t> ids;
  std::set<std::string> unique;
  std::vector<Entry> entries;
  for (const auto &kv : windows->fields()) {
    if (!ops::check_format("window-label", kv.first)) {
      why = "an invalid window label";
      return false;
    }
    if (!kv.second.is_array()) {
      why = "a window entry is not an array";
      return false;
    }
    for (const auto &v : kv.second.items()) {
      Entry e;
      if (!parse_entry(v, kv.first, e, ids, unique, why)) return false;
      entries.push_back(std::move(e));
      if (entries.size() > kMaxEntries) {
        why = "more than " + std::to_string(kMaxEntries) + " entries";
        return false;
      }
    }
  }
  out = std::move(entries);
  return true;
}

std::string serialize(const std::vector<Entry> &entries, std::string_view app_id) {
  std::map<std::string, std::vector<const Entry *>> by_label;
  for (const auto &e : entries) by_label[e.label].push_back(&e);
  json::Value windows = json::Value::object();
  for (auto &kv : by_label) {
    std::sort(kv.second.begin(), kv.second.end(), [](const Entry *a, const Entry *b) { return a->id < b->id; });
    json::Value list = json::Value::array();
    for (const Entry *e : kv.second) {
      json::Value o = json::Value::object();
      o.set("id", json::Value::number(static_cast<int64_t>(e->id)));
      o.set("path", json::Value::string(e->value));
      o.set("access", json::Value::string(e->permission));
      o.set("recursive", json::Value::boolean(e->tree));
      o.set("addedAt", json::Value::number(e->added_at));
      list.push(std::move(o));
    }
    windows.set(kv.first, std::move(list));
  }
  json::Value root = json::Value::object();
  root.set("version", json::Value::number(1));
  root.set("app", json::Value::string(std::string(app_id)));
  root.set("windows", std::move(windows));
  return json::write(root);
}

#if !defined(_WIN32)

namespace {

int write_all(int fd, std::string_view data) {
  size_t off = 0;
  while (off < data.size()) {
    const auto tail = data.substr(off);
    ssize_t n = ::write(fd, tail.data(), tail.size());
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return n == 0 ? EIO : errno;
    off += static_cast<size_t>(n);
  }
  return 0;
}

}  // namespace

int load_file(const std::string &dir, std::string_view app_id, std::vector<Entry> &out, std::string &why) {
  std::string file = (fs::u8path(dir) / kFilename).u8string();
  int fd = ::open(file.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0) {
    if (errno == ENOENT) return ENOENT;
    why = "cannot open the grants file";
    return errno;
  }
  struct stat st {};
  if (::fstat(fd, &st) != 0) {
    int e = errno;
    ::close(fd);
    why = "cannot stat the grants file";
    return e;
  }
  if (!S_ISREG(st.st_mode)) {
    ::close(fd);
    why = "not a regular file";
    return EINVAL;
  }
  if (st.st_size > static_cast<off_t>(kMaxBytes)) {
    ::close(fd);
    why = "larger than 1 MiB";
    return EFBIG;
  }
  // The directory is 0700; tighten a file that predates the mode rule. A
  // failure is not fatal, because the directory still keeps it private.
  if ((st.st_mode & 0777) != 0600) ::fchmod(fd, 0600);
  std::string text;
  std::array<char, 65536> buf;
  for (;;) {
    ssize_t n = ::read(fd, buf.data(), buf.size());
    if (n < 0 && errno == EINTR) continue;
    if (n < 0) {
      int e = errno;
      ::close(fd);
      why = "cannot read the grants file";
      return e;
    }
    if (n == 0) break;
    text.append(buf.data(), static_cast<size_t>(n));
    if (text.size() > kMaxBytes) {
      ::close(fd);
      why = "larger than 1 MiB";
      return EFBIG;
    }
  }
  ::close(fd);
  if (!parse(text, app_id, out, why)) return EINVAL;
  return 0;
}

int save_file(const std::string &dir, std::string_view app_id, const std::vector<Entry> &entries) {
  std::string text = serialize(entries, app_id);
  if (text.size() > kMaxBytes) return EFBIG;
  std::error_code ec;
  fs::create_directories(fs::u8path(dir), ec);
  if (ec) return EIO;
  struct stat ds {};
  if (::lstat(dir.c_str(), &ds) != 0 || !S_ISDIR(ds.st_mode)) return ENOTDIR;
  if (::chmod(dir.c_str(), 0700) != 0) return errno;
  std::string tmpl = (fs::u8path(dir) / ".grants.XXXXXX").u8string();
  std::vector<char> name(tmpl.begin(), tmpl.end());
  name.push_back('\0');
  int fd = ::mkstemp(name.data());
  if (fd < 0) return errno;
  int error = 0;
  if (::fchmod(fd, 0600) != 0) error = errno;
  if (!error) error = write_all(fd, text);
  if (!error && ::fsync(fd) != 0) error = errno;
  if (::close(fd) != 0 && !error) error = errno;
  std::string target = (fs::u8path(dir) / kFilename).u8string();
  if (!error && ::rename(name.data(), target.c_str()) != 0) error = errno;
  if (error) ::unlink(name.data());
  if (error) return error;
  int dirfd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (dirfd >= 0) {
    ::fsync(dirfd);
    ::close(dirfd);
  }
  return 0;
}

#else  // _WIN32

int load_file(const std::string &dir, std::string_view app_id, std::vector<Entry> &out, std::string &why) {
  fs::path file = fs::u8path(dir) / kFilename;
  std::error_code ec;
  auto status = fs::symlink_status(file, ec);
  if (ec || !fs::exists(status)) return ENOENT;
  if (!fs::is_regular_file(status)) {
    why = "not a regular file";
    return EINVAL;
  }
  auto size = fs::file_size(file, ec);
  if (ec) {
    why = "cannot stat the grants file";
    return EIO;
  }
  if (size > kMaxBytes) {
    why = "larger than 1 MiB";
    return EFBIG;
  }
  std::ifstream in(file, std::ios::binary);
  if (!in) {
    why = "cannot read the grants file";
    return EIO;
  }
  std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (text.size() > kMaxBytes) {
    why = "larger than 1 MiB";
    return EFBIG;
  }
  if (!parse(text, app_id, out, why)) return EINVAL;
  return 0;
}

int save_file(const std::string &dir, std::string_view app_id, const std::vector<Entry> &entries) {
  std::string text = serialize(entries, app_id);
  if (text.size() > kMaxBytes) return EFBIG;
  std::error_code ec;
  fs::create_directories(fs::u8path(dir), ec);
  if (ec) return EIO;
  auto status = fs::symlink_status(fs::u8path(dir), ec);
  if (ec || !fs::is_directory(status)) return ENOTDIR;
  fs::permissions(fs::u8path(dir), fs::perms::owner_all, fs::perm_options::replace, ec);
  std::random_device rd;
  fs::path tmp = fs::u8path(dir) / (".grants-" + std::to_string(rd()) + ".tmp");
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) return EIO;
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!out) {
      out.close();
      fs::remove(tmp, ec);
      return EIO;
    }
  }
  fs::permissions(tmp, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, ec);
  fs::path target = fs::u8path(dir) / kFilename;
  fs::rename(tmp, target, ec);
  if (ec) {
    fs::remove(tmp, ec);
    return EIO;
  }
  return 0;
}

#endif

}  // namespace tureen::grants
