// macOS bundle layout, code signing, DMG creation and notarization for
// `tureen build` (specs/core/RUNTIME_DISTRIBUTION.md#packaging-formats).
// Header-only so the CLI and the unit tests share the exact ordering.
//
// Signing order: every Mach-O file and nested `.app`/`.xpc` bundle inside the
// staged app, deepest first, then the app bundle itself. `--deep` is never
// used. The tools are resolved through PATH, so a test can shadow `codesign`,
// `xcrun` and `hdiutil` with scripts.
#pragma once

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "bundle.h"
#include "common.h"
#include "manifest.h"

#if !defined(_WIN32)
#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

namespace tureen::cli {
namespace macos_build {

namespace fsys = std::filesystem;

struct AppLayout {
  std::string top;          // "Tureen modules.app"
  std::string exe_rel;      // top + "/Contents/MacOS/<slug>"
  std::string pack_rel;     // top + "/Contents/Resources/<slug>.tpak"
  std::string resource_rel; // top + "/Contents/Resources"
};

// The same naming rule as `tureen build`: the display name, made safe for a
// single path component, with `.app` appended.
inline AppLayout app_layout(const Manifest &m, const std::string &slug) {
  AppLayout l;
  l.top = m.app.name.empty() ? slug + ".app" : m.app.name + ".app";
  for (char &c : l.top)
    if (c == '/' || c == '\\' || c == ':' || static_cast<unsigned char>(c) < 0x20) c = '-';
  l.exe_rel = l.top + "/Contents/MacOS/" + slug;
  l.pack_rel = l.top + "/Contents/Resources/" + slug + ".tpak";
  l.resource_rel = l.top + "/Contents/Resources";
  return l;
}

inline bool write_text(const std::string &path, const std::string &data) {
  std::ofstream f(path, std::ios::binary | std::ios::trunc);
  if (!f) return false;
  f.write(data.data(), static_cast<std::streamsize>(data.size()));
  return static_cast<bool>(f);
}

// Stages a complete macOS app from the already-verified runtime file (`store`
// materializes it), the asset pack and the optional notices. Bundle entries,
// the icon and Info.plist are added by the same helpers the build uses. The
// error carries the CLI code so `tureen build` reports E_BUNDLE or E_IO.
inline bool stage_app(const Manifest &m, const std::string &project, const std::string &stage, const AppLayout &l,
                      const std::string &runtime_source, const std::string &pack_data,
                      const std::string &notices_data, Error &error) {
  std::error_code ec;
  fsys::create_directories((fsys::u8path(stage) / fsys::u8path(l.exe_rel)).parent_path(), ec);
  fsys::create_directories((fsys::u8path(stage) / fsys::u8path(l.pack_rel)).parent_path(), ec);
  if (ec) {
    error = {"E_IO", "cannot create the app bundle directories", "", kFailure};
    return false;
  }
  const fsys::path exe = fsys::u8path(stage) / fsys::u8path(l.exe_rel);
  std::string copy_error;
  if (!bundle_detail::copy_file(fsys::u8path(runtime_source), exe, copy_error)) {
    error = {"E_IO", "cannot stage the runtime in the app bundle: " + copy_error, "", kFailure};
    return false;
  }
#if !defined(_WIN32)
  if (::chmod(exe.c_str(), 0755) != 0) {
    error = {"E_IO", "cannot make the staged runtime executable", "", kFailure};
    return false;
  }
#endif
  if (!notices_data.empty() &&
      !write_text((fsys::u8path(stage) / fsys::u8path(l.resource_rel) / "THIRD_PARTY_NOTICES.txt").u8string(),
                  notices_data)) {
    error = {"E_IO", "cannot write THIRD_PARTY_NOTICES.txt", "", kFailure};
    return false;
  }
  if (!write_text((fsys::u8path(stage) / fsys::u8path(l.pack_rel)).u8string(), pack_data)) {
    error = {"E_IO", "cannot write the asset pack", "", kFailure};
    return false;
  }
  const std::string exe_dir = fsys::u8path(l.exe_rel).parent_path().generic_string();
  std::string bundle_error;
  if (!stage_bundle(m, project, stage, exe_dir, l.resource_rel, true, bundle_error)) {
    error = {"E_BUNDLE", bundle_error, "check bundle paths in tureen.json", kConfig};
    return false;
  }
  if (!write_text((fsys::u8path(stage) / fsys::u8path(l.top) / "Contents/Info.plist").u8string(),
                  bundle_info_plist(m, fsys::u8path(l.exe_rel).filename().u8string()))) {
    error = {"E_IO", "cannot write Info.plist", "", kFailure};
    return false;
  }
  return true;
}

// Mach-O magic, including universal binaries, either byte order.
inline bool macho_file(const std::string &path) {
  std::ifstream f(path, std::ios::binary);
  std::array<char, 4> b{};
  if (!f.read(b.data(), static_cast<std::streamsize>(b.size()))) return false;
  const auto u = [&](unsigned char x, unsigned char y, unsigned char z, unsigned char w) {
    return static_cast<unsigned char>(b[0]) == x && static_cast<unsigned char>(b[1]) == y &&
           static_cast<unsigned char>(b[2]) == z && static_cast<unsigned char>(b[3]) == w;
  };
  return u(0xFE, 0xED, 0xFA, 0xCE) || u(0xCE, 0xFA, 0xED, 0xFE) ||  // 32-bit
         u(0xFE, 0xED, 0xFA, 0xCF) || u(0xCF, 0xFA, 0xED, 0xFE) ||  // 64-bit
         u(0xCA, 0xFE, 0xBA, 0xBE) || u(0xBE, 0xBA, 0xFE, 0xCA) ||  // universal
         u(0xCA, 0xFE, 0xBA, 0xBF) || u(0xBF, 0xBA, 0xFE, 0xCA);
}

inline bool ends_with(const std::string &s, const char *suffix) {
  const size_t n = std::strlen(suffix);
  return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

struct SignTarget {
  std::string rel;  // relative to the app root, '/' separated
  bool bundle = false;
};

// Every Mach-O file and nested `.app`/`.xpc` bundle below `app_root`, deepest
// first. A nested bundle is signed after the code it contains (its depth is
// smaller) and before the outer app. Symbolic links are never followed.
inline std::vector<SignTarget> sign_targets(const std::string &app_root, std::string *failure = nullptr) {
  std::vector<SignTarget> out;
  std::error_code ec;
  for (fsys::recursive_directory_iterator it(fsys::u8path(app_root), ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code e2;
    const fsys::path &p = it->path();
    if (it->is_symlink(e2)) continue;
    const std::string rel = p.lexically_relative(fsys::u8path(app_root)).generic_string();
    if (it->is_directory(e2)) {
      const std::string name = p.filename().string();
      if (ends_with(name, ".app") || ends_with(name, ".xpc")) out.push_back({rel, true});
    } else if (it->is_regular_file(e2) && macho_file(p.string())) {
      out.push_back({rel, false});
    }
  }
  if (ec && failure) *failure = "cannot enumerate " + app_root + ": " + ec.message();
  std::sort(out.begin(), out.end(), [](const SignTarget &a, const SignTarget &b) {
    const auto depth = [](const std::string &s) { return static_cast<size_t>(std::count(s.begin(), s.end(), '/')); };
    const size_t da = depth(a.rel), db = depth(b.rel);
    if (da != db) return da > db;
    return a.rel < b.rel;
  });
  return out;
}

// Runs `argv` with stdout and stderr captured, stdin from /dev/null, and PATH
// lookup. Returns false when the tool cannot start; `ok` is the exit status.
inline bool run_tool(const std::vector<std::string> &argv, int &status, std::string &output, std::string &error) {
#if defined(_WIN32)
  (void)argv;
  (void)status;
  (void)output;
  error = "macOS tooling is not available on Windows";
  return false;
#else
  status = -1;
  if (argv.empty()) {
    error = "empty command";
    return false;
  }
  std::array<int, 2> fds{};
  if (::pipe(fds.data()) != 0) {
    error = "cannot create a pipe";
    return false;
  }
  ::fcntl(fds[0], F_SETFD, FD_CLOEXEC);
  ::fcntl(fds[1], F_SETFD, FD_CLOEXEC);
  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_adddup2(&fa, fds[1], 1);
  posix_spawn_file_actions_adddup2(&fa, fds[1], 2);
  posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
  std::vector<char *> av;
  auto args = argv;
  for (auto &s : args) av.push_back(s.data());
  av.push_back(nullptr);
  pid_t pid = 0;
  int rc = posix_spawnp(&pid, av[0], &fa, nullptr, av.data(), environ);
  posix_spawn_file_actions_destroy(&fa);
  ::close(fds[1]);
  if (rc != 0) {
    ::close(fds[0]);
    error = "cannot run " + argv[0];
    return false;
  }
  output.clear();
  std::array<char, 8192> buf;
  for (;;) {
    ssize_t n = ::read(fds[0], buf.data(), buf.size());
    if (n < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (n == 0) break;
    if (output.size() + static_cast<size_t>(n) <= (1u << 20)) output.append(buf.data(), static_cast<size_t>(n));
  }
  ::close(fds[0]);
  int st = 0;
  while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {
  }
  status = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
  return true;
#endif
}

// Signs every nested target, deepest first, then the app. Returns the number
// of Mach-O files and nested bundles. A failure names the target and keeps the
// captured tool output, so the caller never reports a signed artifact.
inline bool codesign_app(const std::string &app_root, const std::string &identity, int &binaries, int &bundles,
                         std::string &error) {
  binaries = 0;
  bundles = 0;
  const fsys::path root = fsys::u8path(app_root);
  auto sign = [&](const std::string &path, const std::string &label) {
    std::vector<std::string> argv{"codesign", "--force", "--options", "runtime", "--timestamp",
                                  "--sign", identity, path};
    int status = -1;
    std::string output;
    if (!run_tool(argv, status, output, error)) {
      error = "codesign failed for " + label + ": " + error;
      return false;
    }
    if (status != 0) {
      error = "codesign failed for " + label + " (exit " + std::to_string(status) + ")";
      if (!output.empty()) error += ": " + output.substr(0, 400);
      return false;
    }
    return true;
  };
  std::string enum_error;
  const std::vector<SignTarget> targets = sign_targets(app_root, &enum_error);
  if (!enum_error.empty()) {
    error = enum_error;
    return false;
  }
  for (const SignTarget &t : targets) {
    const std::string path = (root / fsys::u8path(t.rel)).u8string();
    if (!sign(path, t.rel)) return false;
    if (t.bundle) bundles++;
    else binaries++;
  }
  if (!sign(root.u8string(), root.filename().u8string())) return false;
  return true;
}

// The `signing` object of `tureen build --json`. Fields appear only when the
// step ran, so an unsigned build has no `signing` field at all.
inline json::Value signing_report(bool codesign_used, const std::string &identity, int binaries, int bundles,
                                  bool sign_command, bool notarized, const std::string &profile) {
  json::Value s = json::Value::object();
  if (codesign_used) {
    s.set("codesign", json::Value::string(identity));
    s.set("binaries", json::Value::number(binaries));
    if (bundles) s.set("nestedBundles", json::Value::number(bundles));
  }
  if (sign_command) s.set("signCommand", json::Value::boolean(true));
  if (notarized) {
    s.set("notarized", json::Value::boolean(true));
    s.set("profile", json::Value::string(profile));
    s.set("stapled", json::Value::boolean(true));
  }
  return s;
}

// `hdiutil create -volname <name> -srcfolder <app> -ov -format UDZO <out>`.
inline bool make_dmg(const std::string &app_root, const std::string &volume_name, const std::string &out,
                     std::string &error) {
  if (!ends_with(out, ".dmg")) {
    error = "the DMG output path must end with .dmg";
    return false;
  }
  int status = -1;
  std::string output;
  std::vector<std::string> argv{"hdiutil", "create", "-volname", volume_name, "-srcfolder",
                                app_root,  "-ov",    "-format", "UDZO",       out};
  if (!run_tool(argv, status, output, error)) {
    error = "hdiutil is not available: " + error;
    return false;
  }
  if (status != 0) {
    error = "hdiutil create failed (exit " + std::to_string(status) + ")";
    if (!output.empty()) error += ": " + output.substr(0, 400);
    return false;
  }
  std::error_code ec;
  if (!fsys::is_regular_file(fsys::u8path(out), ec)) {
    error = "hdiutil did not produce " + out;
    return false;
  }
  return true;
}

// `xcrun notarytool submit <artifact> --wait --keychain-profile <profile>`.
// Success requires exit 0 and the final "status: Accepted" line, so a tool
// that exits 0 without a decision is not treated as notarized.
inline bool notarize(const std::string &artifact, const std::string &profile, std::string &error) {
  int status = -1;
  std::string output;
  std::vector<std::string> argv{"xcrun", "notarytool", "submit", artifact, "--wait",
                                "--keychain-profile", profile};
  if (!run_tool(argv, status, output, error)) {
    error = "xcrun is not available: " + error;
    return false;
  }
  if (status != 0) {
    error = "notarization failed (exit " + std::to_string(status) + ")";
    if (!output.empty()) error += ": " + output.substr(0, 400);
    return false;
  }
  if (output.find("status: Accepted") == std::string::npos) {
    error = "notarytool did not report \"status: Accepted\"";
    if (!output.empty()) error += ": " + output.substr(0, 400);
    return false;
  }
  return true;
}

// Staple and then validate the attached ticket.
inline bool staple(const std::string &path, std::string &error) {
  int status = -1;
  std::string output;
  if (!run_tool({"xcrun", "stapler", "staple", path}, status, output, error)) {
    error = "xcrun is not available: " + error;
    return false;
  }
  if (status != 0) {
    error = "stapler staple failed for " + path + " (exit " + std::to_string(status) + ")";
    if (!output.empty()) error += ": " + output.substr(0, 400);
    return false;
  }
  if (!run_tool({"xcrun", "stapler", "validate", path}, status, output, error)) {
    error = "xcrun is not available: " + error;
    return false;
  }
  if (status != 0) {
    error = "stapler validate failed for " + path + " (exit " + std::to_string(status) + ")";
    if (!output.empty()) error += ": " + output.substr(0, 400);
    return false;
  }
  return true;
}

}  // namespace macos_build
}  // namespace tureen::cli
