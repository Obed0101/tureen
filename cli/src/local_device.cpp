// A local desktop install is a private copy of a static dev app, not a
// system-wide package. Remote installation requires a paired device backend.
#include "session.h"
#include "manifest.h"

#if !defined(_WIN32)
#include <dirent.h>
#include <array>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <filesystem>
#include <memory>
#endif

namespace tureen::cli {
#if !defined(_WIN32)
namespace {
struct Fd {
  int n;
  explicit Fd(int fd) : n(fd) {}
  ~Fd() { if (n >= 0) ::close(n); }
  Fd(const Fd &) = delete;
};

std::optional<std::string> read_manifest(int dir) {
  Fd file(::openat(dir,"tureen.json",O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK));
  struct stat st{};
  if (file.n < 0 || ::fstat(file.n,&st) || !S_ISREG(st.st_mode)) return {};
  std::string text;
  std::array<char, 4096> buf;
  while (text.size() <= (1u << 20)) {
    auto n = ::read(file.n,buf.data(),buf.size());
    if (!n) return text;
    if (n < 0) return {};
    text.append(buf.data(),static_cast<size_t>(n));
  }
  return {};
}

bool copy_assets(int from, int to, unsigned depth, unsigned &entries, size_t &left) {
  if (depth > 24 || from < 0 || to < 0) return false;
  Fd duplicate(::dup(from));
  if (duplicate.n < 0) return false;
  DIR *d = ::fdopendir(duplicate.n);
  if (!d) return false;
  duplicate.n = -1;  // closedir owns the descriptor only after success
  auto close = [](DIR *dir) { ::closedir(dir); };
  std::unique_ptr<DIR, decltype(close)> dir(d, close);
  for (;;) {
    errno = 0;
    auto e = ::readdir(d);
    if (!e) return errno == 0;
    if (e->d_name[0] == '.') continue;
    const char *name = &e->d_name[0];
    if (++entries > 4096) return false;
    struct stat st{};
    if (::fstatat(from, name, &st, AT_SYMLINK_NOFOLLOW)) return false;
    if (S_ISDIR(st.st_mode)) {
      if (::mkdirat(to,name,0700)) return false;
      Fd src(::openat(from,name,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW));
      Fd dst(::openat(to,name,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW));
      if (!copy_assets(src.n,dst.n,depth+1,entries,left)) return false;
    } else {
      if (!S_ISREG(st.st_mode)) return false;
      Fd src(::openat(from,name,O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC));
      if (src.n < 0 || ::fstat(src.n,&st) || !S_ISREG(st.st_mode) || static_cast<uint64_t>(st.st_size) > left)
        return false;
      Fd dst(::openat(to,name,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600));
      if (dst.n < 0) return false;
      std::array<char, 16384> buf;
      for (;;) {
        auto n = ::read(src.n,buf.data(),buf.size());
        if (n < 0 || static_cast<size_t>(n) > left) return false;
        if (!n) break;
        left -= static_cast<size_t>(n);
        for (ssize_t off = 0; off < n;) {
          auto count = ::write(dst.n,&buf.at(static_cast<size_t>(off)),static_cast<size_t>(n-off));
          if (count <= 0) return false;
          off += count;
        }
      }
    }
  }
}
}  // namespace
#endif

std::optional<json::Value> install_local(const std::string &project, Error &err) {
#if defined(_WIN32)
  (void)project;
  err = {"E_UNSUPPORTED","local dev installation is not available here","",kEnvironment};
  return {};
#else
  auto base = session_dir(err);
  if (!base) return {};
  auto root = find_project(project.empty() ? "." : project);
  Fd project_fd(root ? ::open(root->c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW) : -1);
  auto text = read_manifest(project_fd.n);
  std::string reason;
  auto m = text ? parse_manifest(*text,reason) : std::nullopt;
  if (!m || !m->frontend.dev_url.empty() || m->frontend.root.empty() || m->frontend.root.front() == '.' ||
      m->frontend.root.find('/') != std::string::npos || m->frontend.dev_server == "vite") {
    err = {"E_CONFIG","install requires a static app with a dedicated frontend subdirectory","",kConfig};
    return {};
  }
  const auto &web = m->frontend.root;
  Fd src(::openat(project_fd.n,web.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW));
  std::string dir = join_path(*base,"pkg_XXXXXX");
  if (src.n < 0 || !::mkdtemp(dir.data())) {
    err = {"E_IO","cannot open assets or allocate a private install directory","",kFailure};
    return {};
  }
  std::string dst_name = join_path(dir,web);
  unsigned entries = 0;
  size_t left = 64u << 20;
  bool ok = !::mkdir(dst_name.c_str(),0700);
  Fd dst(::open(dst_name.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW));
  if (!ok || !copy_assets(src.n,dst.n,0,entries,left) || !write_file(join_path(dir,"tureen.json"),*text,true)) {
    std::error_code ignored;
    std::filesystem::remove_all(dir,ignored);
    err = {"E_ASSETS","cannot install assets: link, non-file, I/O error or size limit","",kConfig};
    return {};
  }
  json::Value v = json::Value::object();
  v.set("project",json::Value::string(dir));
  v.set("device",json::Value::string("dev_local"));
  v.set("files",json::Value::number(entries));
  return v;
#endif
}
}  // namespace tureen::cli
