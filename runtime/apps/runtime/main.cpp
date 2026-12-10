// tureen-runtime: the prebuilt release runtime (Phase 5). One binary per
// target and module profile; `tureen build` puts it next to the app's asset
// pack and renames it after the app. Nothing here is app specific.
//
// At start it reads <exe stem>.tpak from its own directory (on macOS also
// ../Resources/<exe stem>.tpak inside an .app bundle), takes tureen.json from
// the pack and serves the assets on tureen://app, decompressing zstd entries
// on first use. `--version` prints the runtime version and profile as JSON.
#include <zstd.h>

#include <charconv>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>

#include "app.h"
#include "pack.h"
#if defined(__linux__) && defined(TUREEN_HAVE_UPDATER)
#include "update_slots.h"
#endif

#if defined(_WIN32)
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace fs = std::filesystem;

namespace {

fs::path self_path() {
#if defined(_WIN32)
  std::wstring buf(32768, L'\0');
  DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
  buf.resize(n);
  return fs::path(buf);
#elif defined(__APPLE__)
  uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  std::string buf(size, '\0');
  if (_NSGetExecutablePath(buf.data(), &size) != 0) return {};
  std::error_code ec;
  fs::path p = fs::canonical(fs::path(buf.c_str()), ec);
  return ec ? fs::path(buf.c_str()) : p;
#else
  std::error_code ec;
  return fs::read_symlink("/proc/self/exe", ec);
#endif
}

std::optional<std::string> read_all(const fs::path &p) {
  std::ifstream f(p, std::ios::binary);
  if (!f) return std::nullopt;
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

std::optional<std::string> find_pack(fs::path &where) {
  fs::path exe = self_path();
  if (exe.empty()) return std::nullopt;
  std::vector<fs::path> candidates{exe.parent_path() / (exe.stem().string() + ".tpak")};
#if defined(__APPLE__)
  candidates.push_back(exe.parent_path().parent_path() / "Resources" / (exe.stem().string() + ".tpak"));
#endif
  for (const fs::path &c : candidates)
    if (auto data = read_all(c)) {
      where = c;
      return data;
    }
  return std::nullopt;
}

// Decoded assets, kept for the life of the process: the runtime hands out
// string_views into them.
class Assets {
 public:
  explicit Assets(std::string buf) : buf_(std::move(buf)) {}
  bool load(std::string &error) {
    auto p = tureen::pack::parse(buf_, error);
    if (!p) return false;
    pack_ = std::move(*p);
    return true;
  }

  // The runtime asks for "/index.html"; pack paths have no leading slash.
  std::optional<tureen::AssetFile> lookup(std::string_view path) {
    if (!path.empty() && path.front() == '/') path.remove_prefix(1);
    const tureen::pack::Entry *e = pack_.find(path);
    if (!e) return std::nullopt;
    if (e->encoding == tureen::pack::Encoding::Stored) return tureen::AssetFile{pack_.stored(*e), {}};
    std::lock_guard<std::mutex> lock(mu_);
    auto it = decoded_.find(e->path);
    if (it == decoded_.end()) {
      std::string out(static_cast<size_t>(e->size), '\0');
      std::string_view in = pack_.stored(*e);
      size_t n = ZSTD_decompress(out.data(), out.size(), in.data(), in.size());
      if (ZSTD_isError(n) || n != e->size) {
        std::fprintf(stderr, "tureen: asset %s is corrupt\n", e->path.c_str());
        return std::nullopt;
      }
      it = decoded_.emplace(e->path, std::move(out)).first;
    }
    return tureen::AssetFile{it->second, {}};
  }

  const tureen::pack::Pack &pack() const { return pack_; }

 private:
  std::string buf_;
  tureen::pack::Pack pack_;
  std::mutex mu_;
  std::map<std::string, std::string, std::less<>> decoded_;
};

}  // namespace

int main(int argc, char **argv) {
  app::g_argc = argc;
  app::g_argv = argv;
  app::g_packaged = true;
  if (argc == 2 && std::strcmp(argv[1], "--list-modules") == 0) {
    tureen::Runtime rt;
    if (!app::configure(rt, "{}")) return 2;
    for (const auto &name : rt.registered_modules()) std::puts(name.c_str());
    return 0;
  }
#if defined(__linux__) && defined(TUREEN_HAVE_UPDATER)
  const fs::path exe = self_path();
  const bool probe = argc == 2 && std::strcmp(argv[1], "--tureen-update-check") == 0;
  const bool trial = argc > 2 && tureen::update::slot(exe.parent_path().filename()) &&
                     std::strcmp(argv[1], tureen::update::kTrialFlag) == 0;
  static int ready_fd = -1;
  if (trial) {
    auto end = argv[2] + std::strlen(argv[2]);
    auto fd = std::from_chars(argv[2], end, ready_fd);
    struct stat st{};
    if (fd.ec != std::errc{} || fd.ptr != end || ready_fd <= STDERR_FILENO || fstat(ready_fd, &st) != 0 ||
        !S_ISFIFO(st.st_mode) || (fcntl(ready_fd, F_GETFL) & O_ACCMODE) != O_WRONLY ||
        fcntl(ready_fd, F_SETFD, FD_CLOEXEC) < 0) return 2;
    for (int i = 1; i < argc - 1; ++i) argv[i] = argv[i + 2];
    app::g_argc = argc -= 2;
  } else if (!probe) {
    try {
      const bool version = argc == 2 && std::strcmp(argv[1], "--version") == 0;
      int status = tureen::update::launch(exe, argv, !version);
      if (status >= 0) return status;
    } catch (const std::exception &e) {
      std::fprintf(stderr, "tureen: invalid update state: %s\n", e.what());
      return 2;
    }
  }
#endif
  if (argc == 2 && std::strcmp(argv[1], "--version") == 0) {
    std::printf("{\"runtime\":\"%s\",\"profile\":\"%s\",\"webview\":\"%s\"}\n", tureen::runtime_version(),
                TUREEN_RUNTIME_PROFILE, tureen_pal_webview_version());
    return 0;
  }
  fs::path where;
  auto buf = find_pack(where);
  if (!buf) {
    std::fprintf(stderr, "tureen: no asset pack next to the executable (expected <name>.tpak); "
                         "build the app with `tureen build`\n");
    return 2;
  }
  // The pack's string_views point into the buffer Assets owns.
  auto assets = std::make_shared<Assets>(std::move(*buf));
  std::string error;
  if (!assets->load(error)) {
    std::fprintf(stderr, "tureen: %s: %s\n", where.string().c_str(), error.c_str());
    return 2;
  }
  std::string manifest = assets->pack().manifest;
#if defined(__linux__) && defined(TUREEN_HAVE_UPDATER)
  if (probe || trial) {
    auto m = tureen::parse_manifest(manifest, error);
    if (!m || !tureen::parse_module_config(m->modules, error)) return 2;
    std::ifstream identity(exe.parent_path() / ".tureen-identity");
    std::string id, version;
    if (!std::getline(identity, id) || !std::getline(identity, version) ||
        m->app.id != id || m->app.version != version) return 2;
    const std::string url = m->windows.empty() ? "/index.html" : m->windows.front().url;
    std::string entry = url.substr(0, url.find_first_of("?#"));
    if (entry == "/") entry = "/index.html";
    if (!assets->lookup(entry)) return 2;
    if (probe) return tureen::update::kHealthy;
  }
#endif
  tureen::Runtime rt;
  rt.set_assets([assets](std::string_view path) { return assets->lookup(path); });
  tureen::WindowOptions opts;
#if defined(__linux__) && defined(TUREEN_HAVE_UPDATER)
  if (trial) opts.initial_load = [](int ok) {
    if (!ok || write(ready_fd, "R", 1) != 1) _exit(2);
    close(ready_fd);
  };
#endif
  return app::run_manifest(rt, opts, manifest);
}
