// $APPDATA/window-state.json (P5a). The file is page-writable, so entries
// are validated field by field: an invalid entry is ignored with a log line.
#include "window_state.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <filesystem>
#include <fstream>
#include <iterator>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#include <random>
#endif

#include "json.h"
#include "ops.h"

namespace fs = std::filesystem;

namespace tureen::winstate {

namespace {

constexpr const char *kFilename = "window-state.json";

bool parse_entry(const json::Value &v, Entry &e, std::string &why) {
  if (!v.is_object()) {
    why = "not an object";
    return false;
  }
  for (const auto &f : v.fields()) {
    if (f.first != "x" && f.first != "y" && f.first != "width" && f.first != "height" &&
        f.first != "maximized" && f.first != "visible" && f.first != "fullscreen" && f.first != "decorations") {
      why = "unknown field \"" + f.first + "\"";
      return false;
    }
  }
  auto integer = [](const json::Value *x) -> std::optional<int64_t> {
    return x && x->is_number() ? x->as_int() : std::nullopt;
  };
  const json::Value *x = v.get("x");
  const json::Value *y = v.get("y");
  const json::Value *width = v.get("width");
  const json::Value *height = v.get("height");
  bool any_geometry = x || y || width || height;
  bool all_geometry = x && y && width && height;
  if (any_geometry && !all_geometry) {
    why = "x, y, width and height must appear together";
    return false;
  }
  if (all_geometry) {
    auto xv = integer(x), yv = integer(y), wv = integer(width), hv = integer(height);
    if (!xv || !yv || !wv || !hv) {
      why = "geometry is not an integer";
      return false;
    }
    if (*xv < -kMaxCoordinate || *xv > kMaxCoordinate || *yv < -kMaxCoordinate || *yv > kMaxCoordinate) {
      why = "a position is out of range";
      return false;
    }
    if (*wv < kMinSize || *wv > kMaxSize || *hv < kMinSize || *hv > kMaxSize) {
      why = "a size is outside the supported range";
      return false;
    }
    e.geometry = true;
    e.x = static_cast<int>(*xv);
    e.y = static_cast<int>(*yv);
    e.width = static_cast<int>(*wv);
    e.height = static_cast<int>(*hv);
  }
  auto flag = [&](const char *name, std::optional<bool> &out) {
    const json::Value *f = v.get(name);
    if (!f) return true;
    if (!f->is_bool()) {
      why = std::string(name) + " is not a boolean";
      return false;
    }
    out = f->as_bool();
    return true;
  };
  std::optional<bool> maximized;
  if (!flag("maximized", maximized) || !flag("visible", e.visible) || !flag("fullscreen", e.fullscreen) ||
      !flag("decorations", e.decorations))
    return false;
  e.maximized = maximized.value_or(false);
  if (!e.geometry) {
    why = "no geometry";
    return false;
  }
  return true;
}

}  // namespace

bool parse(std::string_view text, std::map<std::string, Entry> &out, std::vector<std::string> &ignored,
           std::string &why) {
  out.clear();
  ignored.clear();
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
  if (root.fields().size() != 2 || !root.get("version") || !root.get("windows")) {
    why = "expected exactly a version and a windows object";
    return false;
  }
  const json::Value *version = root.get("version");
  if (!version->is_number() || version->as_int() != 1) {
    why = "unsupported version";
    return false;
  }
  const json::Value *windows = root.get("windows");
  if (!windows->is_object()) {
    why = "windows is not an object";
    return false;
  }
  for (const auto &kv : windows->fields()) {
    if (out.size() >= kMaxLabels) {
      ignored.push_back("more than " + std::to_string(kMaxLabels) + " labels");
      break;
    }
    if (!ops::check_format("window-label", kv.first)) {
      ignored.push_back("label \"" + kv.first.substr(0, 64) + "\": invalid label");
      continue;
    }
    Entry e;
    std::string reason;
    if (!parse_entry(kv.second, e, reason)) {
      ignored.push_back("label \"" + kv.first + "\": " + reason);
      continue;
    }
    out.emplace(kv.first, e);
  }
  return true;
}

std::string serialize(const std::map<std::string, Entry> &entries) {
  json::Value windows = json::Value::object();
  size_t count = 0;
  for (const auto &kv : entries) {
    if (count++ >= kMaxLabels) break;
    json::Value o = json::Value::object();
    o.set("x", json::Value::number(kv.second.x));
    o.set("y", json::Value::number(kv.second.y));
    o.set("width", json::Value::number(kv.second.width));
    o.set("height", json::Value::number(kv.second.height));
    o.set("maximized", json::Value::boolean(kv.second.maximized));
    if (kv.second.visible) o.set("visible", json::Value::boolean(*kv.second.visible));
    if (kv.second.fullscreen) o.set("fullscreen", json::Value::boolean(*kv.second.fullscreen));
    if (kv.second.decorations) o.set("decorations", json::Value::boolean(*kv.second.decorations));
    windows.set(kv.first, std::move(o));
  }
  json::Value root = json::Value::object();
  root.set("version", json::Value::number(1));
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

int load_file(const std::string &dir, std::map<std::string, Entry> &out, std::vector<std::string> &ignored,
              std::string &why) {
  std::string file = (fs::u8path(dir) / kFilename).u8string();
  int fd = ::open(file.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0) {
    if (errno == ENOENT) return ENOENT;
    why = "cannot open the window state file";
    return errno;
  }
  struct stat st {};
  if (::fstat(fd, &st) != 0) {
    int e = errno;
    ::close(fd);
    why = "cannot stat the window state file";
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
  std::string text;
  std::array<char, 65536> buf;
  for (;;) {
    ssize_t n = ::read(fd, buf.data(), buf.size());
    if (n < 0 && errno == EINTR) continue;
    if (n < 0) {
      int e = errno;
      ::close(fd);
      why = "cannot read the window state file";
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
  if (!parse(text, out, ignored, why)) return EINVAL;
  return 0;
}

int save_file(const std::string &dir, const std::map<std::string, Entry> &entries) {
  std::string text = serialize(entries);
  if (text.size() > kMaxBytes) return EFBIG;
  std::error_code ec;
  fs::create_directories(fs::u8path(dir), ec);
  if (ec) return EIO;
  struct stat ds {};
  if (::lstat(dir.c_str(), &ds) != 0 || !S_ISDIR(ds.st_mode)) return ENOTDIR;
  std::string tmpl = (fs::u8path(dir) / ".window-state.XXXXXX").u8string();
  std::vector<char> name(tmpl.begin(), tmpl.end());
  name.push_back('\0');
  int fd = ::mkstemp(name.data());
  if (fd < 0) return errno;
  int error = 0;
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

int load_file(const std::string &dir, std::map<std::string, Entry> &out, std::vector<std::string> &ignored,
              std::string &why) {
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
    why = "cannot stat the window state file";
    return EIO;
  }
  if (size > kMaxBytes) {
    why = "larger than 1 MiB";
    return EFBIG;
  }
  std::ifstream in(file, std::ios::binary);
  if (!in) {
    why = "cannot read the window state file";
    return EIO;
  }
  std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (text.size() > kMaxBytes) {
    why = "larger than 1 MiB";
    return EFBIG;
  }
  if (!parse(text, out, ignored, why)) return EINVAL;
  return 0;
}

int save_file(const std::string &dir, const std::map<std::string, Entry> &entries) {
  std::string text = serialize(entries);
  if (text.size() > kMaxBytes) return EFBIG;
  std::error_code ec;
  fs::create_directories(fs::u8path(dir), ec);
  if (ec) return EIO;
  auto status = fs::symlink_status(fs::u8path(dir), ec);
  if (ec || !fs::is_directory(status)) return ENOTDIR;
  std::random_device rd;
  fs::path tmp = fs::u8path(dir) / (".window-state-" + std::to_string(rd()) + ".tmp");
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
  fs::path target = fs::u8path(dir) / kFilename;
  fs::rename(tmp, target, ec);
  if (ec) {
    fs::remove(tmp, ec);
    return EIO;
  }
  return 0;
}

#endif

}  // namespace tureen::winstate
