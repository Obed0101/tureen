#include "store.h"
#include "ui.h"

#include <fcntl.h>
#include <sys/stat.h>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#include <process.h>
#else
#include <sys/file.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif
#include <zstd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <tuple>

#if defined(__linux__)
#include <linux/fs.h>
#endif

#include "blake3.h"
#include "http.h"
#include "manifest.h"
#include "minisign.h"
#include "pack.h"
#include "plugin_model.h"

#ifndef TUREEN_TRUSTED_KEYS
#define TUREEN_TRUSTED_KEYS ""
#endif
#ifndef TUREEN_RELEASE_ORIGIN
#define TUREEN_RELEASE_ORIGIN ""
#endif

namespace tureen::cli::store {

using json::Value;
namespace fs = std::filesystem;

namespace {

constexpr uint64_t kDefaultBudget = 1ull << 30;
constexpr size_t kMaxManifest = 1u << 20;
constexpr uint64_t kMaxBlob = 512ull << 20;

std::string text_or(const Value &v, const char *key, std::string def = {}) {
  const Value *f = v.get(key);
  return f && f->is_string() ? f->text() : def;
}

bool valid_name(std::string_view s, size_t max = 64) {
  if (s.empty() || s.size() > max) return false;
  for (char c : s)
    if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.')) return false;
  return s != "." && s != "..";
}

bool valid_hex32(std::string_view s) {
  if (s.size() != 64) return false;
  for (char c : s)
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  return true;
}

// Windows has no mode bits: files keep the ACL inherited from the store
// directory (under the user's profile), and read-only attributes would
// only get in the way of `tureen cache clean`.
int set_mode(const std::string &p, int mode) {
#if defined(_WIN32)
  (void)p;
  (void)mode;
  return 0;
#else
  return ::chmod(p.c_str(), static_cast<mode_t>(mode));
#endif
}

std::string pid_text() {
#if defined(_WIN32)
  return std::to_string(_getpid());
#else
  return std::to_string(::getpid());
#endif
}

bool mkdirs(const std::string &p, int mode = 0755) {
  std::error_code ec;
  fs::create_directories(p, ec);
  if (ec) return false;
  set_mode(p, mode);
  return is_dir(p);
}

uint64_t tree_size(const std::string &dir) {
  uint64_t total = 0;
  std::error_code ec;
  for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator();
       it.increment(ec))
    if (it->is_regular_file(ec)) total += it->file_size(ec);
  return total;
}

std::vector<minisign::PublicKey> trusted_keys() {
  std::vector<minisign::PublicKey> keys;
  std::string all = TUREEN_TRUSTED_KEYS;
  size_t start = 0;
  while (start <= all.size()) {
    size_t end = all.find_first_of(";, ", start);
    std::string k = all.substr(start, end == std::string::npos ? std::string::npos : end - start);
    if (!k.empty())
      if (auto pk = minisign::parse_public_key(k)) keys.push_back(*pk);
    if (end == std::string::npos) break;
    start = end + 1;
  }
  return keys;
}

bool is_url(const std::string &o) { return o.rfind("https://", 0) == 0 || o.rfind("http://", 0) == 0; }

// Reads `rel` from the origin. 404s and missing files return nullopt with
// E_NOT_FOUND; transport errors with E_NETWORK.
std::optional<std::string> origin_get(const std::string &origin, const std::string &rel, size_t max, Error &err) {
  if (is_url(origin)) {
    std::string url = origin + (origin.back() == '/' ? "" : "/") + rel;
    http::Response r = http::get(url, max);
    if (!r.error.empty()) {
      err = {"E_NETWORK", r.error, "check the network and the origin (--origin)", kNetwork};
      return std::nullopt;
    }
    if (r.status == 404) {
      err = {"E_NOT_FOUND", url + " not found", "check the version and target", kNetwork};
      return std::nullopt;
    }
    if (r.status != 200) {
      err = {"E_NETWORK", url + ": HTTP " + std::to_string(r.status), "", kNetwork};
      return std::nullopt;
    }
    return std::move(r.body);
  }
  std::string path = join_path(origin, rel);
  if (!is_file(path)) {
    err = {"E_NOT_FOUND", path + " not found", "check the version and target", kNetwork};
    return std::nullopt;
  }
  auto data = read_file(path, max);
  if (!data) err = {"E_IO", "cannot read " + path + " (or larger than " + format_size(max) + ")", "", kFailure};
  return data;
}

Value file_json(const FileRef &f) {
  Value o = Value::object();
  o.set("path", Value::string(f.path));
  o.set("blake3", Value::string(f.blake3));
  o.set("size", Value::number(static_cast<int64_t>(f.size)));
  o.set("mode", Value::string(f.exec ? "exec" : "file"));
  if (f.zstd) o.set("zstd", Value::number(static_cast<int64_t>(f.zstd)));
  return o;
}

Value id_json(const ArtifactId &id) {
  Value o = Value::object();
  o.set("name", Value::string(id.name));
  o.set("version", Value::string(id.version));
  o.set("target", Value::string(id.target));
  o.set("profile", Value::string(id.profile));
  o.set("flavor", Value::string(id.flavor));
  return o;
}

}  // namespace

// ---------------------------------------------------------------- basics

std::string blake3_raw(std::string_view data) {
  blake3_hasher h;
  blake3_hasher_init(&h);
  blake3_hasher_update(&h, data.data(), data.size());
  std::array<unsigned char, BLAKE3_OUT_LEN> out{};
  blake3_hasher_finalize(&h, out.data(), out.size());
  std::string bytes(out.size(), '\0');
  std::memcpy(bytes.data(), out.data(), out.size());
  return bytes;
}

std::string blake3_hex(std::string_view data) { return minisign::hex(blake3_raw(data)); }

std::string ArtifactId::label() const { return name + " " + version + " " + target + " " + profile + " " + flavor; }
std::string ArtifactId::file_stem() const { return name + "-" + target + "-" + profile + "-" + flavor; }
bool ArtifactId::operator==(const ArtifactId &o) const {
  return name == o.name && version == o.version && target == o.target && profile == o.profile && flavor == o.flavor;
}

bool ArtifactId::valid() const {
  return valid_name(name, 32) && valid_version(version) && valid_target(target) &&
         valid_name(profile, 32) && valid_name(flavor, 32);
}

const FileRef *Artifact::file(std::string_view path) const {
  for (const FileRef &f : files)
    if (f.path == path) return &f;
  return nullptr;
}

std::string host_target() {
#if defined(__x86_64__) || defined(_M_X64)
  const char *arch = "x64";
#elif defined(__aarch64__) || defined(_M_ARM64)
  const char *arch = "arm64";
#else
  const char *arch = "unknown";
#endif
#if defined(_WIN32)
  return std::string("windows-") + arch;
#elif defined(__APPLE__)
  return std::string("macos-") + arch;
#else
  return std::string("linux-") + arch;
#endif
}

bool valid_target(std::string_view t) {
  static constexpr std::array known = {"linux-x64", "linux-arm64", "windows-x64", "windows-arm64", "macos-arm64", "macos-x64"};
  for (const char *k : known)
    if (t == k) return true;
  return false;
}

bool valid_version(std::string_view v) {
  if (v.empty() || v.size() > 64 || !std::isdigit(static_cast<unsigned char>(v[0]))) return false;
  int dots = 0;
  for (char c : v) {
    if (c == '.') dots++;
    else if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-')) return false;
  }
  return dots >= 2;
}

int compare_versions(std::string_view a, std::string_view b) {
  auto split = [](std::string_view v, std::string_view &pre) {
    size_t dash = v.find('-');
    pre = dash == std::string_view::npos ? std::string_view() : v.substr(dash + 1);
    std::vector<long> n;
    std::string_view core = v.substr(0, dash);
    size_t s = 0;
    for (;;) {
      size_t d = core.find('.', s);
      n.push_back(std::strtol(std::string(core.substr(s, d - s)).c_str(), nullptr, 10));
      if (d == std::string_view::npos) break;
      s = d + 1;
    }
    return n;
  };
  std::string_view pa, pb;
  auto na = split(a, pa), nb = split(b, pb);
  for (size_t i = 0; i < std::max(na.size(), nb.size()); i++) {
    long x = i < na.size() ? na[i] : 0, y = i < nb.size() ? nb[i] : 0;
    if (x != y) return x < y ? -1 : 1;
  }
  if (pa.empty() != pb.empty()) return pa.empty() ? 1 : -1;
  return pa < pb ? -1 : pa > pb ? 1 : 0;
}

std::optional<uint64_t> parse_size(std::string_view s) {
  size_t i = 0;
  while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) i++;
  if (i == 0 || i > 15) return std::nullopt;
  uint64_t n = std::strtoull(std::string(s.substr(0, i)).c_str(), nullptr, 10);
  std::string unit(s.substr(i));
  for (char &c : unit) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  static constexpr std::array<std::pair<const char *, uint64_t>, 11> units{{
      {"", 1}, {"b", 1}, {"k", 1000}, {"kb", 1000}, {"kib", 1024}, {"m", 1000000}, {"mb", 1000000},
      {"mib", 1ull << 20}, {"g", 1000000000}, {"gb", 1000000000}, {"gib", 1ull << 30}}};
  for (const auto &u : units)
    if (unit == u.first && n <= 9007199254740991ULL / u.second) return n * u.second;
  return std::nullopt;
}

std::string format_size(uint64_t b) {
  std::array<char, 32> buf{};
  if (b >= (1ull << 30)) std::snprintf(buf.data(), buf.size(), "%.2f GiB", static_cast<double>(b) / (1ull << 30));
  else if (b >= (1ull << 20)) std::snprintf(buf.data(), buf.size(), "%.2f MiB", static_cast<double>(b) / (1ull << 20));
  else if (b >= 1024) std::snprintf(buf.data(), buf.size(), "%.1f KiB", static_cast<double>(b) / 1024);
  else std::snprintf(buf.data(), buf.size(), "%llu B", static_cast<unsigned long long>(b));
  return buf.data();
}

// ---------------------------------------------------------------- manifests

std::optional<Artifact> parse_artifact(std::string_view raw, std::string &error) {
  auto pr = json::parse(raw, json::Limits{kMaxManifest, 16});
  if (!pr.ok() || !pr.value.is_object()) {
    error = "manifest is not valid JSON";
    return std::nullopt;
  }
  const Value &v = pr.value;
  Artifact a;
  a.id = {text_or(v, "name"), text_or(v, "version"), text_or(v, "target"), text_or(v, "profile"), text_or(v, "flavor")};
  if (!a.id.valid()) {
    error = "manifest has an invalid name, version, target, profile or flavor";
    return std::nullopt;
  }
  const Value *files = v.get("files");
  if (!files || !files->is_array() || files->items().empty() || files->items().size() > 256) {
    error = "manifest needs 1 to 256 files";
    return std::nullopt;
  }
  std::set<std::string> seen;
  for (const Value &f : files->items()) {
    FileRef r;
    r.path = text_or(f, "path");
    r.blake3 = text_or(f, "blake3");
    const Value *size = f.get("size");
    const Value *z = f.get("zstd");
    std::string mode = text_or(f, "mode", "file");
    const auto length = size ? size->as_int().value_or(-1) : -1;
    const auto compressed = z ? z->as_int().value_or(-1) : 0;
    if (!pack::valid_entry_path(r.path) || !seen.insert(r.path).second || !valid_hex32(r.blake3) ||
        length < 0 || static_cast<uint64_t>(length) > kMaxBlob ||
        (mode != "exec" && mode != "file") || (z && compressed <= 0)) {
      error = "manifest has an invalid file entry";
      return std::nullopt;
    }
    r.size = static_cast<uint64_t>(length);
    r.exec = mode == "exec";
    r.zstd = static_cast<uint64_t>(compressed);
    if (r.zstd > kMaxBlob) {
      error = "manifest has an invalid file entry";
      return std::nullopt;
    }
    a.files.push_back(std::move(r));
  }
  if (const Value *m = v.get("modules"); m && m->is_array())
    for (const Value &x : m->items())
      if (x.is_string() && valid_name(x.text())) a.modules.push_back(x.text());
  a.raw = std::string(raw);
  a.hash = blake3_hex(raw);
  return a;
}

std::string write_artifact(const ArtifactId &id, const std::vector<FileRef> &files,
                           const std::vector<std::string> &modules) {
  Value v = id_json(id);
  Value fl = Value::array();
  std::vector<FileRef> sorted = files;
  std::sort(sorted.begin(), sorted.end(), [](const FileRef &a, const FileRef &b) { return a.path < b.path; });
  for (const FileRef &f : sorted) fl.push(file_json(f));
  v.set("files", std::move(fl));
  Value ms = Value::array();
  std::vector<std::string> mods = modules;
  std::sort(mods.begin(), mods.end());
  for (const std::string &m : mods) ms.push(Value::string(m));
  v.set("modules", std::move(ms));
  return json::write(v) + "\n";
}

// ---------------------------------------------------------------- lock

namespace {
void close_fd(int fd) {
#if defined(_WIN32)
  ::_close(fd);
#else
  ::close(fd);
#endif
}
}  // namespace

Lock &Lock::operator=(Lock &&o) noexcept {
  if (this != &o) {
    if (fd_ >= 0) close_fd(fd_);
    fd_ = o.fd_;
    o.fd_ = -1;
  }
  return *this;
}

Lock::~Lock() {
  if (fd_ >= 0) close_fd(fd_);
}

std::optional<Lock> Lock::take(const std::string &path, bool exclusive, Error &err) {
#if defined(_WIN32)
  int fd = ::_open(path.c_str(), _O_RDWR | _O_CREAT | _O_BINARY | _O_NOINHERIT, _S_IREAD | _S_IWRITE);
#else
  int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
#endif
  if (fd < 0) {
    err = {"E_IO", "cannot open " + path + ": " + std::strerror(errno), "", kEnvironment};
    return std::nullopt;
  }
#if defined(_WIN32)
  // A byte-range lock on the whole file; closing the handle releases it.
  OVERLAPPED ov{};
  if (!LockFileEx(reinterpret_cast<HANDLE>(_get_osfhandle(fd)), exclusive ? LOCKFILE_EXCLUSIVE_LOCK : 0, 0, MAXDWORD,
                  MAXDWORD, &ov)) {
    close_fd(fd);
    err = {"E_IO", "cannot lock the store", "", kEnvironment};
    return std::nullopt;
  }
#else
  while (::flock(fd, exclusive ? LOCK_EX : LOCK_SH) != 0)
    if (errno != EINTR) {
      close_fd(fd);
      err = {"E_IO", "cannot lock the store", "", kEnvironment};
      return std::nullopt;
    }
#endif
  Lock l;
  l.fd_ = fd;
  return l;
}

// ---------------------------------------------------------------- store

std::optional<Store> Store::open(Error &err) {
  std::string home;
  if (const char *h = std::getenv("TUREEN_HOME"); h && *h) {
    home = h;
  } else {
#if defined(_WIN32)
    if (const char *l = std::getenv("LOCALAPPDATA"); l && *l) home = std::string(l) + "\\tureen\\cache";
#elif defined(__APPLE__)
    const char *u = std::getenv("HOME");
    if (u && *u) home = std::string(u) + "/Library/Caches/tureen";
#else
    if (const char *x = std::getenv("XDG_CACHE_HOME"); x && *x == '/') home = std::string(x) + "/tureen";
    else if (const char *u = std::getenv("HOME"); u && *u) home = std::string(u) + "/.cache/tureen";
#endif
  }
  if (home.empty()) {
    err = {"E_NO_HOME", "cannot find a cache directory", "set TUREEN_HOME", kEnvironment};
    return std::nullopt;
  }
  if (auto r = real_path(home)) home = *r;
  if (!mkdirs(home, 0700) || !mkdirs(home + "/store/b3") || !mkdirs(home + "/index") || !mkdirs(home + "/tmp", 0700)) {
    err = {"E_IO", "cannot create the store at " + home, "check permissions or set TUREEN_HOME", kEnvironment};
    return std::nullopt;
  }
  if (auto r = real_path(home)) home = *r;
  Store s;
  s.home_ = home;
  return s;
}

std::optional<Lock> Store::lock(bool exclusive, Error &err) const {
  return Lock::take(home_ + "/lock", exclusive, err);
}

std::string Store::blob_path(const std::string &hash) const {
  return home_ + "/store/b3/" + hash.substr(0, 2) + "/" + hash;
}

bool Store::has_blob(const std::string &hash) const { return valid_hex32(hash) && is_file(blob_path(hash)); }

bool Store::put_blob(const FileRef &f, const std::string &data, Error &err) const {
  if (data.size() != f.size || blake3_hex(data) != f.blake3) {
    err = {"E_HASH_MISMATCH", f.path + ": content does not match the signed manifest (size or BLAKE3)",
           "the download was altered or corrupted; retry or use another origin", kVerification};
    return false;
  }
  std::string final = blob_path(f.blake3);
  if (is_file(final)) {
    if (f.exec) set_mode(final, 0555);
    return true;
  }
  mkdirs(home_ + "/store/b3/" + f.blake3.substr(0, 2));
  std::string tmp = home_ + "/tmp/" + f.blake3 + "." + pid_text();
  if (!write_file(tmp, data) || set_mode(tmp, f.exec ? 0555 : 0444) != 0 || !replace_file(tmp, final)) {
    std::remove(tmp.c_str());
    err = {"E_IO", "cannot write " + final, "check free space and permissions", kEnvironment};
    return false;
  }
  return true;
}

bool Store::materialize(const FileRef &f, const std::string &dest, Error &err) const {
  std::string src = blob_path(f.blake3);
  bool cloned = false;
#if defined(__linux__) && defined(FICLONE)
  int in = ::open(src.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (in >= 0) {
    int out = ::open(dest.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (out >= 0) {
      cloned = ::ioctl(out, FICLONE, in) == 0;
      ::close(out);
      if (!cloned) ::unlink(dest.c_str());
    }
    ::close(in);
  }
#endif
  // Verify the clone itself, or copy the exact bytes that passed verification.
  auto data = read_file(cloned ? dest : src, f.size);
  if (!data || data->size() != f.size || blake3_hex(*data) != f.blake3) {
    err = {"E_STORE_CORRUPT", "store blob for " + f.path + " is missing or corrupt",
           "run `tureen cache verify`, then fetch the runtime again", kVerification};
    return false;
  }
  if ((!cloned && !write_file(dest, *data, true)) || set_mode(dest, f.exec ? 0755 : 0644) != 0) {
    err = {"E_IO", "cannot write " + dest, "", kFailure};
    return false;
  }
  return true;
}

std::string Store::index_path(const ArtifactId &id) const {
  return home_ + "/index/" + id.name + "/" + id.version + "/" + id.target + "/" + id.profile + "/" + id.flavor +
         ".json";
}

std::optional<Artifact> Store::load(const ArtifactId &id) const {
  if (!id.valid()) return std::nullopt;
  auto raw = read_file(index_path(id), kMaxManifest);
  if (!raw) return std::nullopt;
  auto sig = read_file(index_path(id) + ".minisig", 8192);
  if (!sig || !minisign::verify(*raw, *sig, trusted_keys()).ok) return std::nullopt;
  std::string e;
  auto a = parse_artifact(*raw, e);
  if (!a || !(a->id == id)) return std::nullopt;
  return a;
}

bool Store::save(const Artifact &a, const std::string &signature, Error &err) const {
  std::string p = index_path(a.id);
  mkdirs(p.substr(0, p.rfind('/')));
  std::string tmp = home_ + "/tmp/index." + pid_text();
  if (!write_file(tmp + ".sig", signature) || !write_file(tmp, a.raw) || !replace_file(tmp + ".sig", p + ".minisig") ||
      !replace_file(tmp, p)) {
    err = {"E_IO", "cannot write " + p, "", kEnvironment};
    return false;
  }
  return true;
}

std::vector<Artifact> Store::list() const {
  std::vector<Artifact> out;
  std::error_code ec;
  for (auto it = fs::recursive_directory_iterator(home_ + "/index", ec); !ec && it != fs::recursive_directory_iterator();
       it.increment(ec)) {
    if (!it->is_regular_file(ec) || it->path().extension() != ".json") continue;
    auto raw = read_file(it->path().string(), kMaxManifest);
    std::string e;
    if (!raw) continue;
    auto a = parse_artifact(*raw, e);
    if (a && fs::path(index_path(a->id)) == it->path()) out.push_back(std::move(*a));
  }
  std::sort(out.begin(), out.end(), [](const Artifact &a, const Artifact &b) {
    if (a.id.name != b.id.name) return a.id.name < b.id.name;
    if (a.id.target != b.id.target) return a.id.target < b.id.target;
    if (a.id.profile != b.id.profile) return a.id.profile < b.id.profile;
    if (a.id.flavor != b.id.flavor) return a.id.flavor < b.id.flavor;
    return compare_versions(a.id.version, b.id.version) > 0;
  });
  return out;
}

bool Store::complete(const Artifact &a) const {
  for (const FileRef &f : a.files)
    if (!has_blob(f.blake3)) return false;
  return true;
}

std::vector<std::string> Store::projects() const {
  std::vector<std::string> out;
  auto raw = read_file(home_ + "/projects.json", 4u << 20);
  if (!raw) return out;
  auto pr = json::parse(*raw, json::Limits{4u << 20, 8});
  if (!pr.ok()) return out;
  if (const Value *p = pr.value.get("projects"); p && p->is_array())
    for (const Value &x : p->items())
      if (x.is_string() && !x.text().empty() && fs::path(x.text()).is_absolute()) out.push_back(x.text());
  return out;
}

namespace {
bool write_projects(const std::string &home, std::vector<std::string> ps) {
  std::sort(ps.begin(), ps.end());
  ps.erase(std::unique(ps.begin(), ps.end()), ps.end());
  Value arr = Value::array();
  for (auto &p : ps) arr.push(Value::string(p));
  Value v = Value::object();
  v.set("projects", std::move(arr));
  std::string tmp = home + "/tmp/projects." + pid_text();
  return write_file(tmp, json::write(v) + "\n") && replace_file(tmp, home + "/projects.json");
}
}  // namespace

void Store::register_project(const std::string &root) const {
  auto ps = projects();
  if (std::find(ps.begin(), ps.end(), root) != ps.end()) return;
  ps.push_back(root);
  write_projects(home_, ps);
}

uint64_t Store::budget() const {
  auto raw = read_file(home_ + "/config.json", 65536);
  if (raw) {
    auto pr = json::parse(*raw);
    if (const Value *m = pr.ok() ? pr.value.get("maxSize") : nullptr) {
      const auto limit = m->as_int().value_or(0);
      if (limit > 0) return static_cast<uint64_t>(limit);
    }
  }
  return kDefaultBudget;
}

bool Store::set_budget(uint64_t bytes, Error &err) const {
  Value v = Value::object();
  v.set("maxSize", Value::number(static_cast<int64_t>(bytes)));
  if (!write_file(home_ + "/config.json", json::write(v) + "\n")) {
    err = {"E_IO", "cannot write config.json", "", kEnvironment};
    return false;
  }
  return true;
}

uint64_t Store::size() const { return tree_size(home_ + "/store") + tree_size(home_ + "/index"); }

json::Value Store::status() const {
  Value out = Value::object();
  out.set("home", Value::string(home_));
  uint64_t total = size();
  out.set("bytes", Value::number(static_cast<int64_t>(total)));
  out.set("budget", Value::number(static_cast<int64_t>(budget())));
  Value arts = Value::array();
  for (const Artifact &a : list()) {
    Value o = id_json(a.id);
    uint64_t bytes = 0;
    for (const FileRef &f : a.files) bytes += f.size;
    o.set("bytes", Value::number(static_cast<int64_t>(bytes)));
    o.set("complete", Value::boolean(complete(a)));
    arts.push(std::move(o));
  }
  out.set("artifacts", std::move(arts));
  size_t blobs = 0;
  std::error_code ec;
  for (auto it = fs::recursive_directory_iterator(home_ + "/store", ec); !ec && it != fs::recursive_directory_iterator();
       it.increment(ec))
    if (it->is_regular_file(ec)) blobs++;
  out.set("blobs", Value::number(static_cast<int64_t>(blobs)));
  Value ps = Value::array();
  for (const std::string &p : projects()) ps.push(Value::string(p));
  out.set("projects", std::move(ps));
  GcOptions dry;
  dry.dry_run = true;
  Value g = gc(dry);
  out.set("reclaimable", *g.get("freed"));
  return out;
}

json::Value Store::gc(const GcOptions &o) const {
  uint64_t before = size();
  // Prune projects that no longer exist; collect their locked artifacts.
  std::vector<std::string> alive;
  std::vector<ArtifactId> project_roots;
  for (const std::string &p : projects()) {
    if (!is_file(join_path(p, "tureen.json"))) continue;
    alive.push_back(p);
    Error e;
    if (auto lock = read_lockfile(p, e))
      for (const LockEntry &l : *lock) project_roots.push_back(l.id);
  }
  if (!o.dry_run) write_projects(home_, alive);
  auto is_project_root = [&](const ArtifactId &id) {
    auto same = [&](const ArtifactId &r) { return r == id; };
    return std::any_of(project_roots.begin(), project_roots.end(), same) ||
           std::any_of(o.protect.begin(), o.protect.end(), same);
  };
  // list() is sorted newest first within each (name, target, profile, flavor).
  std::vector<Artifact> all = list();
  std::vector<const Artifact *> keep, latest_only, drop;
  std::map<std::string, int> seen;
  for (const Artifact &a : all) {
    int &n = seen[a.id.name + "/" + a.id.target + "/" + a.id.profile + "/" + a.id.flavor];
    bool latest = n < o.keep_latest;
    n++;
    if (is_project_root(a.id)) keep.push_back(&a);
    else if (latest) latest_only.push_back(&a);
    else drop.push_back(&a);
  }
  auto blob_bytes = [&](const std::vector<const Artifact *> &set) {
    std::map<std::string, uint64_t> blobs;
    for (const Artifact *a : set)
      for (const FileRef &f : a->files) blobs[f.blake3] = f.size;
    uint64_t total = 0;
    for (auto &b : blobs) total += b.second;
    return total;
  };
  // Over budget: also drop the "latest" roots, oldest version first, but
  // never what a registered project has locked.
  if (o.max_size) {
    std::vector<const Artifact *> kept = keep;
    kept.insert(kept.end(), latest_only.begin(), latest_only.end());
    std::sort(latest_only.begin(), latest_only.end(), [](const Artifact *a, const Artifact *b) {
      return compare_versions(a->id.version, b->id.version) < 0;
    });
    while (!latest_only.empty() && blob_bytes(kept) > *o.max_size) {
      const Artifact *victim = latest_only.front();
      latest_only.erase(latest_only.begin());
      kept.erase(std::find(kept.begin(), kept.end(), victim));
      drop.push_back(victim);
    }
  }
  std::set<std::string> referenced;
  for (const auto *set : {&keep, &latest_only})
    for (const Artifact *a : *set)
      for (const FileRef &f : a->files) referenced.insert(f.blake3);
  Value removed = Value::array();
  for (const Artifact *a : drop) {
    removed.push(id_json(a->id));
    if (!o.dry_run) {
      std::string p = index_path(a->id);
      std::remove(p.c_str());
      std::remove((p + ".minisig").c_str());
    }
  }
  uint64_t freed = 0;
  int64_t blobs_removed = 0;
  std::error_code ec;
  std::vector<std::string> doomed;
  for (auto it = fs::recursive_directory_iterator(home_ + "/store", ec); !ec && it != fs::recursive_directory_iterator();
       it.increment(ec)) {
    if (!it->is_regular_file(ec)) continue;
    std::string name = it->path().filename().string();
    if (!referenced.count(name)) {
      freed += it->file_size(ec);
      blobs_removed++;
      doomed.push_back(it->path().string());
    }
  }
  if (!o.dry_run) {
    for (const std::string &d : doomed) std::remove(d.c_str());
    // Empty index directories (deepest first) and partial downloads.
    std::vector<std::string> dirs;
    for (auto it = fs::recursive_directory_iterator(home_ + "/index", ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
      if (it->is_directory(ec)) dirs.push_back(it->path().string());
    std::sort(dirs.begin(), dirs.end(), [](const std::string &a, const std::string &b) { return a.size() > b.size(); });
    for (const std::string &d : dirs) fs::remove(d, ec);  // only empty ones
    for (auto &e : fs::directory_iterator(home_ + "/tmp", ec)) std::remove(e.path().string().c_str());
  }
  uint64_t after = o.dry_run ? before - std::min(before, freed) : size();
  Value out = Value::object();
  out.set("removed", std::move(removed));
  out.set("blobsRemoved", Value::number(blobs_removed));
  out.set("freed", Value::number(static_cast<int64_t>(freed)));
  out.set("bytesBefore", Value::number(static_cast<int64_t>(before)));
  out.set("bytesAfter", Value::number(static_cast<int64_t>(after)));
  out.set("projects", Value::number(static_cast<int64_t>(alive.size())));
  bool over = o.max_size && after > *o.max_size;
  out.set("overBudget", Value::boolean(over));
  if (o.max_size) out.set("maxSize", Value::number(static_cast<int64_t>(*o.max_size)));
  out.set("dryRun", Value::boolean(o.dry_run));
  return out;
}

json::Value Store::verify(bool &all_ok) const {
  all_ok = true;
  Value bad = Value::array();
  int64_t checked = 0;
  std::error_code ec;
  std::vector<std::string> corrupt;
  for (auto it = fs::recursive_directory_iterator(home_ + "/store", ec); !ec && it != fs::recursive_directory_iterator();
       it.increment(ec)) {
    if (!it->is_regular_file(ec)) continue;
    checked++;
    std::string name = it->path().filename().string();
    auto data = read_file(it->path().string(), kMaxBlob);
    if (!data || blake3_hex(*data) != name) {
      Value b = Value::object();
      b.set("blob", Value::string(name));
      b.set("problem", Value::string("content does not match its BLAKE3 name; removed"));
      bad.push(std::move(b));
      corrupt.push_back(it->path().string());
    }
  }
  for (const std::string &c : corrupt) std::remove(c.c_str());
  auto keys = trusted_keys();
  Value manifests = Value::array();
  for (const Artifact &a : list()) {
    auto sig = read_file(index_path(a.id) + ".minisig", 8192);
    minisign::Result r = sig ? minisign::verify(a.raw, *sig, keys) : minisign::Result{false, "signature missing", ""};
    Value m = id_json(a.id);
    m.set("signature", Value::string(r.ok ? "valid" : r.error));
    m.set("complete", Value::boolean(complete(a)));
    if (!r.ok) {
      Value b = Value::object();
      b.set("manifest", Value::string(a.id.label()));
      b.set("problem", Value::string(r.error));
      bad.push(std::move(b));
    }
    manifests.push(std::move(m));
  }
  all_ok = bad.items().empty();
  Value out = Value::object();
  out.set("blobsChecked", Value::number(checked));
  out.set("manifests", std::move(manifests));
  out.set("problems", std::move(bad));
  return out;
}

// ---------------------------------------------------------------- downloads

std::optional<std::string> resolve_origin(const Args &a, Error &err) {
  std::string o;
  if (auto v = a.get("--origin")) o = *v;
  else if (const char *e = std::getenv("TUREEN_RELEASE_ORIGIN"); e && *e) o = e;
  else o = TUREEN_RELEASE_ORIGIN;
  if (o.empty()) {
    err = {"E_NO_ORIGIN", "no release origin is configured in this build",
           "pass --origin <https URL or directory> or set TUREEN_RELEASE_ORIGIN", kEnvironment};
    return std::nullopt;
  }
  if (o.rfind("file://", 0) == 0) o = o.substr(7);
  if (o.rfind("http://", 0) == 0) {
    err = {"E_INSECURE_ORIGIN", "plain http origins are not allowed", "use https:// or a local directory", kUsage};
    return std::nullopt;
  }
  if (!is_url(o)) {
    auto r = real_path(o);
    if (!r || !is_dir(*r)) {
      err = {"E_NO_ORIGIN", "origin directory " + o + " does not exist", "", kEnvironment};
      return std::nullopt;
    }
    o = *r;
  }
  while (o.size() > 1 && o.back() == '/') o.pop_back();
  return o;
}

namespace {

std::optional<Artifact> fetch_verified(const Store &s, const ArtifactId &id, const std::string &origin, Error &err,
                                       Value *report) {
  auto keys = trusted_keys();
  if (keys.empty()) {
    err = {"E_NO_TRUSTED_KEY", "this build of tureen has no pinned release key, so it cannot verify downloads",
           "use a release build of tureen, or build it with -DTUREEN_TRUSTED_KEYS=<minisign public key>",
           kVerification};
    return std::nullopt;
  }
  std::string base = "v" + id.version + "/" + id.file_stem() + ".json";
  auto raw = origin_get(origin, base, kMaxManifest, err);
  if (!raw) return std::nullopt;
  auto sig = origin_get(origin, base + ".minisig", 8192, err);
  if (!sig) return std::nullopt;
  minisign::Result r = minisign::verify(*raw, *sig, keys);
  if (!r.ok) {
    err = {"E_SIGNATURE", id.label() + ": manifest signature check failed: " + r.error,
           "the manifest or its signature was altered, or it was signed by an untrusted key; do not use this origin",
           kVerification};
    return std::nullopt;
  }
  std::string perr;
  auto a = parse_artifact(*raw, perr);
  if (!a) {
    err = {"E_MANIFEST", id.label() + ": " + perr, "", kVerification};
    return std::nullopt;
  }
  if (!(a->id == id)) {
    err = {"E_MANIFEST_MISMATCH", "the signed manifest describes " + a->id.label() + ", not " + id.label(),
           "the origin served a different artifact", kVerification};
    return std::nullopt;
  }
  uint64_t downloaded = 0, need = 0;
  int64_t fetched = 0, missing = 0;
  for (const FileRef &f : a->files) {
    if (s.has_blob(f.blake3)) continue;
    need += f.zstd ? f.zstd : f.size;
    missing++;
  }
  ui::Progress progress("downloading " + id.label());
  auto counts = [&] {
    return std::to_string(fetched) + "/" + std::to_string(missing) + " files, " + ui::bytes(downloaded) + " of " +
           ui::bytes(need);
  };
  for (const FileRef &f : a->files) {
    if (s.has_blob(f.blake3)) continue;
    progress.update(counts());
    std::string rel = "v" + id.version + "/" + f.blake3 + (f.zstd ? ".zst" : "");
    auto body = origin_get(origin, rel, static_cast<size_t>(f.zstd ? f.zstd : f.size), err);
    if (!body) return std::nullopt;
    downloaded += body->size();
    std::string data;
    if (f.zstd) {
      unsigned long long n = ZSTD_getFrameContentSize(body->data(), body->size());
      if (n != f.size) {
        err = {"E_HASH_MISMATCH", f.path + ": compressed download does not match the signed manifest", "",
               kVerification};
        return std::nullopt;
      }
      data.resize(static_cast<size_t>(f.size));
      size_t got = ZSTD_decompress(data.data(), data.size(), body->data(), body->size());
      if (ZSTD_isError(got) || got != f.size) {
        err = {"E_HASH_MISMATCH", f.path + ": compressed download is corrupt", "", kVerification};
        return std::nullopt;
      }
    } else {
      data = std::move(*body);
    }
    if (!s.put_blob(f, data, err)) return std::nullopt;
    fetched++;
  }
  if (missing) progress.finish(counts() + ", verified");
  if (!s.save(*a, *sig, err)) return std::nullopt;
  if (report) {
    report->set("downloaded", Value::boolean(true));
    report->set("downloadedBytes", Value::number(static_cast<int64_t>(downloaded)));
    report->set("blobsFetched", Value::number(fetched));
  }
  return a;
}

}  // namespace

std::optional<Artifact> ensure(const Store &s, const ArtifactId &id, const std::optional<std::string> &origin,
                               bool offline, Error &err, Value *report) {
  if (!id.valid()) {
    err = {"E_USAGE", "invalid artifact identifier", "", kUsage};
    return std::nullopt;
  }
  {
    auto l = s.lock(false, err);
    if (!l) return std::nullopt;
    if (auto a = s.load(id); a && s.complete(*a)) {
      if (report) report->set("downloaded", Value::boolean(false));
      return a;
    }
  }
  if (offline) {
    bool partial = false;
    {
      Error le;
      if (auto l = s.lock(false, le)) partial = s.load(id).has_value();
    }
    err = {"E_NOT_IN_STORE",
           id.label() + (partial ? " is incomplete in the store (blobs missing or removed by `tureen cache verify`)"
                                 : " is not in the store") +
               " and --offline was given",
           "run `tureen runtime fetch` while online, or `tureen cache import <dir>`", kUnavailable};
    return std::nullopt;
  }
  if (!origin) {
    // The caller passes the error from resolve_origin in `err`.
    if (err.code.empty())
      err = {"E_NO_ORIGIN", id.label() + " is not in the store and no origin is configured",
             "pass --origin or set TUREEN_RELEASE_ORIGIN", kEnvironment};
    return std::nullopt;
  }
  std::optional<Artifact> a;
  {
    auto l = s.lock(true, err);
    if (!l) return std::nullopt;
    if (auto have = s.load(id); have && s.complete(*have)) return have;  // another process got it
    a = fetch_verified(s, id, *origin, err, report);
  }
  if (!a) return std::nullopt;
  // Opportunistic GC when the download pushed the store over its budget.
  uint64_t budget = s.budget();
  if (s.size() > budget) {
    Error e;
    if (auto l = s.lock(true, e)) {
      GcOptions o;
      o.max_size = budget;
      for (const Artifact &x : s.list())
        if (x.id.name == id.name && x.id.target == id.target && x.id.version == id.version) o.protect.push_back(x.id);
      Value g = s.gc(o);
      if (report) report->set("gc", std::move(g));
    }
  }
  return a;
}

int import_dir(const Store &s, const std::string &dir, Value &report, Error &err) {
  auto root = real_path(dir);
  if (!root || !is_dir(*root)) {
    err = {"E_NOT_FOUND", dir + " is not a directory", "", kUsage};
    return err.exit;
  }
  Value items = Value::array();
  std::error_code ec;
  std::vector<fs::path> manifests;
  for (auto &vd : fs::directory_iterator(*root, ec)) {
    if (!vd.is_directory(ec) || vd.path().filename().string().rfind('v', 0) != 0) continue;
    for (auto &f : fs::directory_iterator(vd.path(), ec))
      if (f.path().extension() == ".json" && is_file(f.path().string() + ".minisig")) manifests.push_back(f.path());
  }
  std::sort(manifests.begin(), manifests.end());
  if (manifests.empty()) {
    err = {"E_NOT_FOUND", "no signed manifests (v<version>/<name>.json + .minisig) in " + *root, "", kUsage};
    return err.exit;
  }
  for (const fs::path &m : manifests) {
    auto raw = read_file(m.string(), kMaxManifest);
    std::string perr;
    auto a = raw ? parse_artifact(*raw, perr) : std::nullopt;
    if (!a) {
      err = {"E_MANIFEST", m.filename().string() + ": " + (raw ? perr : "unreadable"), "", kVerification};
      return err.exit;
    }
    Value r = id_json(a->id);
    if (!ensure(s, a->id, root, false, err, &r)) return err.exit;
    items.push(std::move(r));
  }
  report.set("imported", std::move(items));
  return kOk;
}

// ---------------------------------------------------------------- lockfile

std::optional<Lockfile> read_lockfile_full(const std::string &project, Error &err) {
  std::string path = join_path(project, "tureen.lock");
  if (!is_file(path)) return Lockfile{1, {}, {}};
  auto raw = read_file(path, 1u << 20);
  if (!raw) {
    err = {"E_LOCKFILE", "cannot read tureen.lock", "check the file permissions", kConfig};
    return std::nullopt;
  }
  return parse_lockfile_full(*raw, err);
}

std::optional<Lockfile> parse_lockfile_full(std::string_view raw, Error &err) {
  auto bad = [&](const std::string &msg) -> std::optional<Lockfile> {
    err = {"E_LOCKFILE", "tureen.lock " + msg, "fix or delete tureen.lock, then run `tureen runtime fetch`", kConfig};
    return std::nullopt;
  };
  auto pr = json::parse(raw, json::Limits{1u << 20});
  if (!pr.ok() || !pr.value.is_object()) return bad("is not a valid JSON lockfile");
  const Value &root = pr.value;
  const Value *ver = root.get("lockfileVersion");
  const auto parsed_version = ver ? ver->as_int() : std::nullopt;
  if (!parsed_version) return bad("has a missing or invalid lockfileVersion");
  int64_t version = *parsed_version;
  if (version != 1 && version != 2) return bad("uses an unsupported lockfileVersion (this CLI understands 1 and 2)");
  std::set<std::string> allowed;
  if (version == 1) {
    allowed = {"lockfileVersion", "runtimes"};
  } else {
    allowed = {"lockfileVersion", "runtimes", "plugins"};
  }
  for (const auto &f : root.fields())
    if (!allowed.count(f.first))
      return bad(std::string("has an unknown ") + (version == 1 ? "" : "or invalid ") + "key \"" + f.first + "\"");
  const Value *rs = root.get("runtimes");
  if (!rs || !rs->is_array()) return bad("has no runtimes array");
  const Value *ps = root.get("plugins");
  if (version == 2 && (!ps || !ps->is_array())) return bad("is version 2 but has no plugins array");
  Lockfile out;
  out.version = static_cast<int>(version);
  for (const Value &e : rs->items()) {
    if (!e.is_object()) return bad("has an invalid runtime entry");
    for (const auto &f : e.fields())
      if (f.first != "name" && f.first != "version" && f.first != "target" && f.first != "profile" &&
          f.first != "flavor" && f.first != "manifest")
        return bad("has an unknown runtime entry key \"" + f.first + "\"");
    LockEntry l;
    l.id = {text_or(e, "name"), text_or(e, "version"), text_or(e, "target"), text_or(e, "profile"),
            text_or(e, "flavor")};
    l.manifest = text_or(e, "manifest");
    if (!valid_name(l.id.name, 32) || !valid_version(l.id.version) ||
        (!valid_target(l.id.target) && l.id.target != "ios-arm64") ||
        !valid_name(l.id.profile, 32) || !valid_name(l.id.flavor, 32) || !valid_hex32(l.manifest))
      return bad("has an invalid runtime entry");
    out.runtimes.push_back(std::move(l));
  }
  if (version == 1) return out;
  std::set<std::string> plugin_names;
  for (const Value &e : ps->items()) {
    if (!e.is_object()) return bad("has an invalid plugin entry");
    for (const auto &f : e.fields())
      if (f.first != "name" && f.first != "version" && f.first != "abi" && f.first != "manifest" &&
          f.first != "files")
        return bad("has an unknown plugin entry key \"" + f.first + "\"");
    PluginLockEntry p;
    p.name = text_or(e, "name");
    p.version = text_or(e, "version");
    p.manifest = text_or(e, "manifest");
    const Value *abi = e.get("abi");
    const auto abi_number = abi ? abi->as_int().value_or(0) : 0;
    if (!valid_name(p.name, 32) || !plugin::valid_version(p.version) || !valid_hex32(p.manifest) ||
        abi_number < 1 || abi_number > 1000 ||
        !plugin_names.insert(p.name).second)
      return bad("has an invalid plugin entry");
    p.abi = static_cast<int>(abi_number);
    const Value *files = e.get("files");
    if (!files || !files->is_array() || files->items().empty() || files->items().size() > 128)
      return bad("has an invalid plugin files array for \"" + p.name + "\"");
    std::set<std::string> paths;
    for (const Value &f : files->items()) {
      if (!f.is_object()) return bad("has an invalid plugin file entry");
      for (const auto &k : f.fields())
        if (k.first != "path" && k.first != "target" && k.first != "size" && k.first != "blake3")
          return bad("has an unknown plugin file key \"" + k.first + "\"");
      PluginFilePin pin;
      pin.path = text_or(f, "path");
      pin.target = text_or(f, "target");
      pin.blake3 = text_or(f, "blake3");
      const Value *size = f.get("size");
      const auto file_size = size ? size->as_int().value_or(0) : 0;
      if (!plugin::valid_package_path(pin.path) || !paths.insert(pin.path).second ||
          (!pin.target.empty() && !plugin::valid_target_name(pin.target)) || !valid_hex32(pin.blake3) || file_size <= 0)
        return bad("has an invalid plugin file pin for \"" + p.name + "\"");
      pin.size = static_cast<uint64_t>(file_size);
      p.files.push_back(std::move(pin));
    }
    out.plugins.push_back(std::move(p));
  }
  return out;
}

bool write_lockfile_full(const std::string &project, const Lockfile &lock, Error &err) {
  auto runtimes = lock.runtimes;
  std::sort(runtimes.begin(), runtimes.end(), [](const LockEntry &a, const LockEntry &b) {
    return std::tie(a.id.name, a.id.target, a.id.flavor) < std::tie(b.id.name, b.id.target, b.id.flavor);
  });
  auto plugins = lock.plugins;
  std::sort(plugins.begin(), plugins.end(), [](const PluginLockEntry &a, const PluginLockEntry &b) {
    return a.name < b.name;
  });
  std::string out = "{\n  \"lockfileVersion\": 2,\n  \"runtimes\": [";
  for (size_t i = 0; i < runtimes.size(); i++) {
    Value o = id_json(runtimes[i].id);
    o.set("manifest", Value::string(runtimes[i].manifest));
    out += (i ? ",\n    " : "\n    ") + json::write(o);
  }
  out += runtimes.empty() ? "],\n  \"plugins\": [" : "\n  ],\n  \"plugins\": [";
  for (size_t i = 0; i < plugins.size(); i++) {
    const PluginLockEntry &p = plugins[i];
    Value o = Value::object();
    o.set("name", Value::string(p.name));
    o.set("version", Value::string(p.version));
    o.set("abi", Value::number(p.abi));
    o.set("manifest", Value::string(p.manifest));
    auto files = p.files;
    std::sort(files.begin(), files.end(), [](const PluginFilePin &a, const PluginFilePin &b) { return a.path < b.path; });
    Value fa = Value::array();
    for (const auto &f : files) {
      Value fv = Value::object();
      fv.set("path", Value::string(f.path));
      if (!f.target.empty()) fv.set("target", Value::string(f.target));
      fv.set("size", Value::number(static_cast<int64_t>(f.size)));
      fv.set("blake3", Value::string(f.blake3));
      fa.push(std::move(fv));
    }
    o.set("files", std::move(fa));
    out += (i ? ",\n    " : "\n    ") + json::write(o);
  }
  out += plugins.empty() ? "]\n}\n" : "\n  ]\n}\n";
  std::string path = join_path(project, "tureen.lock");
  auto old = read_file(path, 1u << 20);
  if (old && *old == out) return true;
  if (!write_file(path, out)) {
    err = {"E_IO", "cannot write " + path, "", kFailure};
    return false;
  }
  return true;
}

std::optional<std::vector<LockEntry>> read_lockfile(const std::string &project, Error &err) {
  auto full = read_lockfile_full(project, err);
  if (!full) return std::nullopt;
  return full->runtimes;
}

std::optional<std::vector<LockEntry>> parse_lockfile(std::string_view raw, Error &err) {
  auto full = parse_lockfile_full(raw, err);
  if (!full) return std::nullopt;
  return full->runtimes;
}

bool write_lockfile(const std::string &project, std::vector<LockEntry> entries, Error &err) {
  Lockfile lock;
  lock.version = 2;
  lock.runtimes = std::move(entries);
  return write_lockfile_full(project, lock, err);
}

bool lock_artifact(const Store &s, const std::string &project, const Artifact &a, Error &err, bool persistent) {
  auto lock = read_lockfile_full(project, err);
  if (!lock) return false;
  lock->version = 2;
  std::vector<LockEntry> next;
  for (const LockEntry &l : lock->runtimes)
    if (!(l.id.name == a.id.name && l.id.target == a.id.target && l.id.flavor == a.id.flavor)) next.push_back(l);
  next.push_back({a.id, a.hash});
  lock->runtimes = std::move(next);
  if (!write_lockfile_full(project, *lock, err)) return false;
  if (!persistent) return true;
  Error e;
  if (auto l = s.lock(true, e)) s.register_project(project);
  return true;
}

ArtifactId resolve_id(const std::vector<LockEntry> &lock, const std::string &name, const std::string &target,
                      const std::string &flavor, std::optional<std::string> version,
                      std::optional<std::string> profile, const LockEntry **locked) {
  *locked = nullptr;
  for (const LockEntry &l : lock)
    if (l.id.name == name && l.id.target == target && l.id.flavor == flavor && (!version || *version == l.id.version) &&
        (!profile || *profile == l.id.profile)) {
      *locked = &l;
      return l.id;
    }
  ArtifactId id;
  id.name = name;
  id.version = version.value_or(cli::version());
  id.target = target;
  id.profile = profile.value_or("minimal");
  id.flavor = flavor;
  return id;
}

std::optional<std::string> dev_runtime_from_store(const std::string *project) {
  Error err;
  auto s = Store::open(err);
  if (!s) return std::nullopt;
  std::optional<Artifact> pick;
  {
    auto l = s->lock(false, err);
    if (!l) return std::nullopt;
    if (project) {
      auto lock = read_lockfile(*project, err);
      if (!lock) return std::nullopt;
      const LockEntry *locked = nullptr;
      ArtifactId id = resolve_id(*lock, "runtime", host_target(), "dev", std::nullopt, std::nullopt, &locked);
      if (locked) {
        pick = s->load(id);
        if (!pick || pick->hash != locked->manifest || !s->complete(*pick)) return std::nullopt;
      }
    }
    if (!pick)
      for (const Artifact &a : s->list())
        if (a.id.name == "runtime" && a.id.target == host_target() && a.id.flavor == "dev" && s->complete(a)) {
          pick = s->load(a.id);  // list is inventory, not proof of authenticity
          if (pick) break;
        }
  }
  if (!pick) return std::nullopt;
#if defined(_WIN32)
  const FileRef *f = pick->file("tureen-dev-runtime.exe");
  if (!f) f = pick->file("tureen-dev-runtime");
#else
  const FileRef *f = pick->file("tureen-dev-runtime");
#endif
  if (!f || !f->exec) return std::nullopt;
  auto bytes = read_file(s->blob_path(f->blake3), f->size);
  if (!bytes || bytes->size() != f->size || blake3_hex(*bytes) != f->blake3) return std::nullopt;
  if (project) lock_artifact(*s, *project, *pick, err);
  return s->blob_path(f->blake3);
}

}  // namespace tureen::cli::store
