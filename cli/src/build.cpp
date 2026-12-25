// `tureen build`: frontend build, asset pack, verified runtime from the
// store, a selected desktop package format, optional signing hook
// (specs/core/RUNTIME_DISTRIBUTION.md#build-pipeline-for-conventional-apps).
// No native code is compiled. The built-in archives use sorted entries,
// fixed timestamps and permissions, and fixed compression levels.
#include "build.h"
#include "../../runtime/src/safety/unsafe.h"
#include "ui.h"

#include <sys/stat.h>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <direct.h>
#include <random>
#else
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <zlib.h>
#include <zstd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iterator>

#include "bundle.h"
#include "macos_build.h"
#include "manifest.h"
#include "pack.h"
#include "plugin.h"
#include "read_beneath.h"
#include "store.h"
#include "worker.h"

#if !defined(_WIN32)
extern char **environ;
#endif
extern "C" const unsigned char tureen_package_sh[];
extern "C" const size_t tureen_package_sh_len;

namespace tureen::cli {

using json::Value;
namespace fs = std::filesystem;

namespace {

int64_t mono_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

struct TempDir {
  std::string path;
  ~TempDir() {
    std::error_code ignored;
    fs::remove_all(path, ignored);
  }
};

#if defined(_WIN32)
// Runs `cmd.exe /d /s /c "cmd args..."` in `cwd` with stdout sent to
// stderr, so --json output stays clean. Returns the exit status, or -1.
int run_shell(const std::string &cmd, const std::string &cwd, const std::vector<std::string> &extra,
              const std::vector<std::string> &env_add) {
  char sys[MAX_PATH];
  UINT n = GetSystemDirectoryA(sys, MAX_PATH);
  if (!n || n >= MAX_PATH) return -1;
  std::string shell = std::string(sys, n) + "\\cmd.exe";
  std::string line = cmd;
  for (const auto &x : extra) line += " \"" + x + "\"";
  std::string cl = "cmd.exe /d /s /c \"" + line + "\"";
  std::vector<std::pair<std::string, std::optional<std::string>>> saved;
  for (const auto &e : env_add) {
    std::string k = e.substr(0, e.find('=')), v = e.substr(e.find('=') + 1);
    const char *old = std::getenv(k.c_str());
    saved.emplace_back(k, old ? std::optional<std::string>(old) : std::nullopt);
    SetEnvironmentVariableA(k.c_str(), v.c_str());
  }
  HANDLE err = GetStdHandle(STD_ERROR_HANDLE), dup = nullptr;
  bool redirect = err && err != INVALID_HANDLE_VALUE &&
                  DuplicateHandle(GetCurrentProcess(), err, GetCurrentProcess(), &dup, 0, TRUE, DUPLICATE_SAME_ACCESS);
  STARTUPINFOA si{};
  si.cb = sizeof si;
  if (redirect) {
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = dup;
    si.hStdError = dup;
  }
  PROCESS_INFORMATION pi{};
  BOOL ok = CreateProcessA(shell.c_str(), cl.data(), nullptr, nullptr, TRUE, 0, nullptr, cwd.c_str(), &si, &pi);
  if (dup) CloseHandle(dup);
  for (const auto &s : saved) SetEnvironmentVariableA(s.first.c_str(), s.second ? s.second->c_str() : nullptr);
  if (!ok) return -1;
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 0;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return static_cast<int>(code);
}

// mkdtemp(): replaces the trailing XXXXXX and creates the directory.
char *make_temp_dir(char *templ) {
  std::string t = templ;
  if (t.size() < 6 || t.compare(t.size() - 6, 6, "XXXXXX") != 0) return nullptr;
  std::random_device rd;
  static const char *chars = "abcdefghijklmnopqrstuvwxyz0123456789";
  for (int attempt = 0; attempt < 100; attempt++) {
    for (size_t i = t.size() - 6; i < t.size(); i++) t[i] = chars[rd() % 36];
    if (_mkdir(t.c_str()) == 0) {
      std::memcpy(templ, t.data(), t.size());
      return templ;
    }
    if (errno != EEXIST) return nullptr;
  }
  return nullptr;
}
#else
char *make_temp_dir(char *templ) { return ::mkdtemp(templ); }

// Runs `sh -c cmd [arg]` in `cwd` with stdout sent to stderr, so --json
// output stays clean. Returns the exit status, or -1.
int run_shell(const std::string &cmd, const std::string &cwd, const std::vector<std::string> &extra,
              const std::vector<std::string> &env_add) {
  std::vector<std::string> argv{"/bin/sh", "-c", cmd, "tureen", cwd};
  argv.insert(argv.end(), extra.begin(), extra.end());
  std::vector<char *> av;
  for (auto &s : argv) av.push_back(s.data());
  av.push_back(nullptr);
  std::vector<std::string> envs;
  // SAFETY: POSIX environ ends with a null pointer. The build must not
  // mutate the process environment while copying its entries for spawn.
  TUREEN_UNSAFE_BEGIN("POSIX environment vector");
  for (char *const *entry = environ; entry && *entry; entry = std::next(entry)) envs.emplace_back(*entry);
  TUREEN_UNSAFE_END();
  envs.insert(envs.end(), env_add.begin(), env_add.end());
  std::vector<char *> ev;
  for (auto &s : envs) ev.push_back(s.data());
  ev.push_back(nullptr);
  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_adddup2(&fa, 2, 1);
  pid_t pid = 0;
  // posix_spawn has no portable chdir action: run through `cd` instead.
  std::string with_cd = "cd -- \"$1\" || exit 1\nshift\n" + cmd;
  av[2] = with_cd.data();
  int rc = posix_spawn(&pid, "/bin/sh", &fa, nullptr, av.data(), ev.data());
  posix_spawn_file_actions_destroy(&fa);
  if (rc != 0) return -1;
  int status = 0;
  while (waitpid(pid, &status, 0) < 0)
    if (errno != EINTR) return -1;
  return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}
#endif

std::string slug_of(const Manifest &m) {
  std::string s;
  for (char c : m.app.name) {
    unsigned char u = static_cast<unsigned char>(c);
    if (std::isalnum(u)) s.push_back(static_cast<char>(std::tolower(u)));
    else if (!s.empty() && s.back() != '-') s.push_back('-');
  }
  while (!s.empty() && s.back() == '-') s.pop_back();
  if (s.empty()) {
    s = m.app.id.substr(m.app.id.rfind('.') + 1);
    for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return s.substr(0, 64);
}

bool precompressed(const std::string &path) {
  static constexpr std::array ext = {".png", ".jpg", ".jpeg", ".gif", ".webp", ".avif", ".woff", ".woff2", ".mp3",
                              ".mp4", ".webm", ".ogg", ".zip", ".gz", ".br", ".zst", ".xz", ".7z", ".pdf"};
  std::string lower = path;
  for (char &c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  for (const char *e : ext) {
    size_t n = std::strlen(e);
    if (lower.size() >= n && lower.compare(lower.size() - n, n, e) == 0) return true;
  }
  return false;
}

// ---- archives ----

struct ArchiveEntry {
  std::string name;  // relative, '/' separated; directories end with '/'
  std::string data;
  bool exec = false;
};

template <size_t Width>
std::array<char, Width> octal(uint64_t v) {
  std::array<char, Width> field{};
  for (size_t i = Width - 1; i > 0; --i) {
    field.at(i - 1) = static_cast<char>('0' + (v & 7));
    v >>= 3;
  }
  return field;
}

Bytef *zlib_bytes(std::string &buffer) {
  // SAFETY: zlib accesses unsigned bytes of live string storage. Callers
  // bound access by size() and keep the buffer stable during the call.
  TUREEN_UNSAFE_BEGIN("zlib byte buffer");
  return reinterpret_cast<Bytef *>(buffer.data());
  TUREEN_UNSAFE_END();
}

std::optional<std::string> tar_gz(std::vector<ArchiveEntry> entries, uint64_t mtime, std::string &error) {
  std::sort(entries.begin(), entries.end(), [](const ArchiveEntry &a, const ArchiveEntry &b) { return a.name < b.name; });
  std::string tar;
  for (const ArchiveEntry &e : entries) {
    std::array<char, 512> h{};
    std::string name = e.name, prefix;
    if (name.size() > 99) {
      size_t cut = name.rfind('/', name.size() - 2);
      if (cut == std::string::npos || cut > 154 || name.size() - cut - 1 > 99) {
        error = "path too long for tar: " + name;
        return std::nullopt;
      }
      prefix = name.substr(0, cut);
      name = name.substr(cut + 1);
    }
    bool dir = !e.name.empty() && e.name.back() == '/';
    // The size and timestamp fields each hold eleven octal digits and NUL.
    constexpr uint64_t max_field = (uint64_t{1} << 33) - 1;
    if (mtime > max_field || (!dir && e.data.size() > max_field)) {
      error = "size or timestamp too large for tar: " + e.name;
      return std::nullopt;
    }
    auto put = [&](size_t at, const auto &field) {
      for (char c : field) h.at(at++) = c;
    };
    put(0, name);
    put(100, octal<8>(dir || e.exec ? 0755 : 0644));
    put(108, octal<8>(0));
    put(116, octal<8>(0));
    put(124, octal<12>(dir ? 0 : e.data.size()));
    put(136, octal<12>(mtime));
    for (size_t i = 148; i < 156; ++i) h.at(i) = ' ';
    h[156] = dir ? '5' : '0';
    put(257, "ustar");
    h[263] = h[264] = '0';
    put(345, prefix);
    unsigned sum = 0;
    for (unsigned char c : h) sum += c;
    put(148, octal<7>(sum));  // six digits, NUL, then the existing space
    tar.append(h.data(), h.size());
    if (!dir) {
      tar += e.data;
      tar.append((512 - e.data.size() % 512) % 512, '\0');
    }
  }
  tar.append(1024, '\0');
  z_stream z{};
  if (deflateInit2(&z, 9, Z_DEFLATED, 15 + 16, 9, Z_DEFAULT_STRATEGY) != Z_OK) {
    error = "zlib init failed";
    return std::nullopt;
  }
  gz_header gh{};
  gh.os = 3;  // Unix, fixed whatever the host
  deflateSetHeader(&z, &gh);
  std::string out(deflateBound(&z, static_cast<uLong>(tar.size())) + 64, '\0');
  z.next_in = zlib_bytes(tar);
  z.avail_in = static_cast<uInt>(tar.size());
  z.next_out = zlib_bytes(out);
  z.avail_out = static_cast<uInt>(out.size());
  int rc = deflate(&z, Z_FINISH);
  out.resize(z.total_out);
  deflateEnd(&z);
  if (rc != Z_STREAM_END) {
    error = "gzip failed";
    return std::nullopt;
  }
  return out;
}

template <class T>
void le(std::string &out, T v) {
  for (size_t i = 0; i < sizeof(T); i++) out.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}

std::optional<std::string> zip(std::vector<ArchiveEntry> entries, std::string &error) {
  std::sort(entries.begin(), entries.end(), [](const ArchiveEntry &a, const ArchiveEntry &b) { return a.name < b.name; });
  std::string out, central;
  const uint16_t dos_time = 0, dos_date = (0 << 9) | (1 << 5) | 1;  // 1980-01-01 00:00
  for (const ArchiveEntry &e : entries) {
    if (e.data.size() > 0xFFFFFFF0u || out.size() > 0xFFFFFFF0u) {
      error = "package larger than 4 GiB (zip64 is not implemented)";
      return std::nullopt;
    }
    bool dir = !e.name.empty() && e.name.back() == '/';
    std::string body = e.data;
    uint32_t crc = static_cast<uint32_t>(crc32(0, zlib_bytes(body), static_cast<uInt>(body.size())));
    uint16_t method = 0;
    if (!dir && !e.data.empty()) {
      z_stream z{};
      if (deflateInit2(&z, 9, Z_DEFLATED, -15, 9, Z_DEFAULT_STRATEGY) != Z_OK) {
        error = "zlib init failed";
        return std::nullopt;
      }
      std::string d(deflateBound(&z, static_cast<uLong>(e.data.size())) + 16, '\0');
      z.next_in = zlib_bytes(body);
      z.avail_in = static_cast<uInt>(body.size());
      z.next_out = zlib_bytes(d);
      z.avail_out = static_cast<uInt>(d.size());
      int rc = deflate(&z, Z_FINISH);
      d.resize(z.total_out);
      deflateEnd(&z);
      if (rc == Z_STREAM_END && d.size() < e.data.size()) {
        body = std::move(d);
        method = 8;
      }
    }
    uint32_t offset = static_cast<uint32_t>(out.size());
    le<uint32_t>(out, 0x04034b50);
    le<uint16_t>(out, 20);
    le<uint16_t>(out, 0x0800);  // UTF-8 names
    le<uint16_t>(out, method);
    le<uint16_t>(out, dos_time);
    le<uint16_t>(out, dos_date);
    le<uint32_t>(out, crc);
    le<uint32_t>(out, static_cast<uint32_t>(body.size()));
    le<uint32_t>(out, static_cast<uint32_t>(e.data.size()));
    le<uint16_t>(out, static_cast<uint16_t>(e.name.size()));
    le<uint16_t>(out, 0);
    out += e.name;
    out += body;
    uint32_t mode = dir ? 040755 : (e.exec ? 0100755 : 0100644);
    le<uint32_t>(central, 0x02014b50);
    le<uint16_t>(central, 0x031E);  // made by Unix, spec 3.0: keeps the exec bit
    le<uint16_t>(central, 20);
    le<uint16_t>(central, 0x0800);
    le<uint16_t>(central, method);
    le<uint16_t>(central, dos_time);
    le<uint16_t>(central, dos_date);
    le<uint32_t>(central, crc);
    le<uint32_t>(central, static_cast<uint32_t>(body.size()));
    le<uint32_t>(central, static_cast<uint32_t>(e.data.size()));
    le<uint16_t>(central, static_cast<uint16_t>(e.name.size()));
    le<uint16_t>(central, 0);
    le<uint16_t>(central, 0);
    le<uint16_t>(central, 0);
    le<uint16_t>(central, 0);
    le<uint32_t>(central, (mode << 16) | (dir ? 0x10 : 0));
    le<uint32_t>(central, offset);
    central += e.name;
  }
  uint32_t cd_offset = static_cast<uint32_t>(out.size());
  out += central;
  le<uint32_t>(out, 0x06054b50);
  le<uint16_t>(out, 0);
  le<uint16_t>(out, 0);
  le<uint16_t>(out, static_cast<uint16_t>(entries.size()));
  le<uint16_t>(out, static_cast<uint16_t>(entries.size()));
  le<uint32_t>(out, static_cast<uint32_t>(central.size()));
  le<uint32_t>(out, cd_offset);
  le<uint16_t>(out, 0);
  return out;
}

// Collects regular files under `dir`, skipping hidden entries and, when the
// dist is the project root, the project's own files.
bool collect(const std::string &dir, const std::string &project, const std::string &out_dir,
             std::vector<std::pair<std::string, std::string>> &files, std::string &error) {
  std::error_code ec;
  bool is_root = fs::equivalent(dir, project, ec);
  for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator();
       it.increment(ec)) {
    std::error_code e2;  // per-entry checks must not end the walk
    std::string rel = it->path().lexically_relative(dir).generic_string();
    std::string first = rel.substr(0, rel.find('/'));
    std::string name = it->path().filename().string();
    bool skip = name.rfind('.', 0) == 0 || fs::equivalent(it->path(), out_dir, e2) ||
                (is_root && (first == "node_modules" || first == "tureen.json" || first == "tureen.lock"));
    if (skip) {
      if (it->is_directory(e2)) it.disable_recursion_pending();
      continue;
    }
    if (it->is_symlink(e2)) {
      error = "symbolic links are not packed: " + rel;
      return false;
    }
    if (!it->is_regular_file(e2)) continue;
    if (!pack::valid_entry_path(rel)) {
      error = "file name not allowed in an asset pack: " + rel;
      return false;
    }
    files.emplace_back(rel, it->path().string());
  }
  if (ec) {
    error = "cannot read " + dir + ": " + ec.message();
    return false;
  }
  return true;
}

}  // namespace

static int build_impl(const std::vector<std::string> &argv, const WorkerFiles *supplied) {
  bool json_out = false;
  for (const auto &x : argv) json_out = json_out || x == "--json";
  std::string perr;
  auto a = parse_args(argv, {"--json", "--help", "--offline", "--skip-frontend", "--sign"},
                      {"--project", "--target", "--format", "--out", "--origin", "--sign-command", "--profile", "--worker",
                       "--codesign", "--notarize"},
                      perr);
  if (!a) return report({"E_USAGE", perr, "", kUsage}, json_out);
  if (a->has("--help")) {
    std::printf(
        "Usage: tureen build [options] [--json]\n\n"
        "Runs frontend.buildCommand, packs frontend.dist (or frontend.root) and packages the app with a\n"
        "verified prebuilt runtime from the store. Nothing is compiled.\n\n"
        "  --target <t>          linux-x64 (tar.gz), windows-x64 (zip), macos-arm64 or macos-x64\n"
        "                        (zipped .app or .dmg); default: %s\n"
        "  --format <f>          Linux: tar.gz (default), deb, rpm, appimage; Windows: zip (default), nsis, msi (x64);\n"
        "                        macOS: app (default, a zipped .app), dmg (needs hdiutil on a macOS host)\n"
        "  --out <dir>           default: <project>/release\n"
        "  --profile <p>         runtime profile (default: the locked one, else minimal)\n"
        "  --skip-frontend       do not run frontend.buildCommand\n"
        "  --worker <wrk_id>     package on a paired worker (--sign requests worker-side signing)\n"
        "  --sign-command <cmd>  run `sh -c '<cmd> \"$1\"'` (Windows: `cmd /c <cmd> \"<path>\"`) on the\n"
        "                        staged executable (or .app) before archiving; $TUREEN_SIGN_TARGET\n"
        "                        holds the target\n"
        "  --codesign <identity> macOS only: sign nested Mach-O files and bundles, then the .app with\n"
        "                        hardened runtime and a timestamp (never --deep)\n"
        "  --notarize <profile>  macOS only: requires --codesign; notarytool --keychain-profile <profile>,\n"
        "                        then staple the .dmg or zipped .app\n"
        "  --offline             use the store only\n"
        "  --origin <o>          where to download a missing runtime\n",
        store::host_target().c_str());
    return kOk;
  }
  int64_t t0 = mono_ms();
  Error err;
  auto dir = project_from(*a, err);
  if (!dir) return report(err, json_out);
  auto text = read_file(join_path(*dir, "tureen.json"), 1u << 20);
  std::string merr;
  auto m = text ? parse_manifest(*text, merr) : std::nullopt;
  if (!m)
    return report({"E_CONFIG", "tureen.json: " + (text ? merr : "cannot read"), "run `tureen doctor`", kConfig},
                  json_out);
  if (m->app.version.find_first_of("/\\") != std::string::npos ||
      m->app.version.find('\0') != std::string::npos)
    return report({"E_CONFIG", "app.version cannot be used in the package filename", "", kConfig}, json_out);
  std::string target = a->get("--target").value_or(store::host_target());
  if (!store::valid_target(target) && !(a->has("--worker") && target == "ios-arm64"))
    return report({"E_USAGE", "unknown target " + target, "", kUsage}, json_out);
  std::string os = target.substr(0, target.find('-'));
  std::string format = "app";
  if (os == "linux") format = "tar.gz";
  else if (os == "ios") format = "ipa";
  else if (os == "windows") format = "zip";
  bool native = false;
  if (auto f = a->get("--format"); f && *f != format) {
    const bool dmg = os == "macos" && *f == "dmg";
    native = (os == "linux" && (*f == "deb" || *f == "rpm" || *f == "appimage")) ||
             (os == "windows" && *f == "nsis") || (target == "windows-x64" && *f == "msi");
    if (!native && !dmg)
      return report({"E_UNSUPPORTED", "format " + *f + " is not implemented for " + target,
                     "see tureen build --help", kEnvironment}, json_out);
#if !defined(__APPLE__)
    if (dmg)
      return report({"E_UNSUPPORTED", "format dmg needs hdiutil on a macOS build host",
                     "build the zipped .app with --format app, then make the dmg on macOS", kEnvironment},
                    json_out);
#endif
#if defined(_WIN32)
    // The format tools run from a POSIX shell script (package.sh).
    return report({"E_UNSUPPORTED", "format " + *f + " needs a Linux or macOS build host",
                   "build the default zip on Windows", kEnvironment}, json_out);
#endif
    format = *f;
  }
  const std::string &version = m->app.version;
  if (version.empty() || version[0] < '0' || version[0] > '9' ||
      version.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.+-") != std::string::npos)
    return report({"E_CONFIG", "app.version must start with a digit and use only letters, digits, dot, plus or hyphen",
                   "", kConfig}, json_out);

  if ((a->has("--worker") && (a->has("--sign-command") || a->has("--origin"))) ||
      (a->has("--sign") && !a->has("--worker")))
    return report({"E_USAGE", "worker builds use worker-local runtimes and signing policy", "", kUsage}, json_out);

  // macOS distribution flags are explicit and never part of the default path.
  const auto codesign_identity = a->get("--codesign");
  const auto notary_profile = a->get("--notarize");
  if ((codesign_identity || notary_profile) && a->has("--worker"))
    return report({"E_USAGE", "worker builds use worker-local signing policy; --codesign and --notarize need a local macOS build",
                   "", kUsage}, json_out);
  if (codesign_identity && a->has("--sign-command"))
    return report({"E_USAGE", "use either --codesign or --sign-command, not both", "", kUsage}, json_out);
  if (notary_profile && !codesign_identity)
    return report({"E_USAGE", "--notarize requires --codesign <identity>; notarization needs a hardened-runtime signature",
                   "", kUsage}, json_out);
  if ((codesign_identity || notary_profile) && os != "macos")
    return report({"E_UNSUPPORTED", "--codesign and --notarize sign a macOS .app", "build with --target macos-arm64 or macos-x64",
                   kEnvironment}, json_out);
  if (notary_profile && format != "app" && format != "dmg")
    return report({"E_UNSUPPORTED", "--notarize supports --format app and dmg", "", kEnvironment}, json_out);
#if !defined(__APPLE__)
  if (codesign_identity || notary_profile)
    return report({"E_UNSUPPORTED", "macOS code signing and notarization need a macOS build host",
                   "run this build on macOS, or use --sign-command for a custom signer", kEnvironment}, json_out);
#endif
  if (notary_profile && !which("xcrun"))
    return report({"E_UNSUPPORTED", "xcrun was not found on PATH", "install the Xcode command line tools", kEnvironment},
                  json_out);

  // 1. Frontend build.
  int64_t fe_ms = 0;
  if (!m->frontend.build_command.empty() && !a->has("--skip-frontend")) {
    int64_t f0 = mono_ms();
    if (!json_out) ui::step(1, 4, "frontend: " + m->frontend.build_command);
    int rc = run_shell(m->frontend.build_command, *dir, {}, {});
    fe_ms = mono_ms() - f0;
    if (rc != 0)
      return report({"E_FRONTEND_BUILD", "frontend.buildCommand failed (exit " + std::to_string(rc) + ")",
                     "run it by hand to see the error", kFailure},
                    json_out);
  }
  int64_t p0 = mono_ms();
  std::string dist_rel = m->frontend.dist.empty() ? m->frontend.root : m->frontend.dist;
  std::string dist = dist_rel == "." ? *dir : join_path(*dir, dist_rel);
  if (!supplied && (!is_dir(dist) || !same_path(real_path(dist).value_or(std::string()), dist)))
    return report({"E_NO_DIST", "frontend output " + dist_rel + " does not exist",
                   "run the frontend build or set frontend.dist in tureen.json", kConfig},
                  json_out);
  std::string out_dir = a->get("--out").value_or(join_path(*dir, "release"));

  // 2. Asset pack.
  if (!json_out) ui::step(2, 4, "assets: " + (supplied ? std::string("worker inputs") : dist_rel));
  std::vector<std::pair<std::string, std::string>> files;
  if (supplied) files = *supplied;
  else if (!collect(dist, *dir, out_dir, files, merr)) return report({"E_ASSETS", merr, "", kConfig}, json_out);
  std::string first_page = m->windows.empty() ? "/index.html" : m->windows.front().url;
  std::string page = first_page.substr(1, first_page.find_first_of("?#") == std::string::npos
                                              ? std::string::npos
                                              : first_page.find_first_of("?#") - 1);
  if (std::none_of(files.begin(), files.end(), [&](const auto &f) { return f.first == page; }))
    return report({"E_ASSETS", "the start page " + page + " is not in " + dist_rel,
                   "check frontend.dist and windows[0].url", kConfig},
                  json_out);
  if (a->has("--worker")) {
    if (!m->plugins.empty())
      return report({"E_UNSUPPORTED", "remote worker builds do not stage plugin packages yet",
                     "build locally or remove plugins for a worker build", kEnvironment}, json_out);
#if defined(_WIN32)
    return report({"E_UNSUPPORTED", "remote worker builds are not implemented on Windows", "", kEnvironment}, json_out);
#else
    std::string ext = format == "tar.gz" ? ".tar.gz" : format == "ipa" ? ".ipa" : ".zip";
    return worker_build(*a, *dir, *text, files, out_dir, slug_of(*m) + "-" + m->app.version + "-" + target + ext, target);
#endif
  }
  std::vector<PluginBuildInfo> plugin_infos;
  std::string plugin_registry;
  if (!m->plugins.empty()) {
    if (!build_plugin_registry(*dir, *m, target, "", plugin_infos, plugin_registry, err)) return report(err, json_out);
  }
  std::vector<pack::Input> inputs;
  uint64_t raw_bytes = 0;
  ZSTD_CCtx *cctx = ZSTD_createCCtx();
  // Worker inputs are numbered files beside the staged project, not paths from the manifest.
  const fs::path asset_root = supplied ? fs::path(*dir).parent_path() : fs::path(*dir);
  for (const auto &f : files) {
    auto data = read_beneath(asset_root.string(), fs::path(f.second).lexically_relative(asset_root), pack::kMaxEntrySize);
    if (!data) {
      ZSTD_freeCCtx(cctx);
      return report({"E_ASSETS", "cannot read " + f.first + " (or larger than 256 MiB)", "", kFailure}, json_out);
    }
    raw_bytes += data->size();
    pack::Input in{f.first, pack::Encoding::Stored, {}, data->size(), store::blake3_raw(*data)};
    if (!precompressed(f.first) && data->size() > 64) {
      std::string z(ZSTD_compressBound(data->size()), '\0');
      size_t n = ZSTD_compressCCtx(cctx, z.data(), z.size(), data->data(), data->size(), 19);
      if (!ZSTD_isError(n) && n < data->size()) {
        z.resize(n);
        in.encoding = pack::Encoding::Zstd;
        in.stored = std::move(z);
      }
    }
    if (in.encoding == pack::Encoding::Stored) in.stored = std::move(*data);
    inputs.push_back(std::move(in));
  }
  ZSTD_freeCCtx(cctx);
  size_t asset_count = inputs.size();
  std::string manifest_text = *text;
  auto packed = plugin_infos.empty() ? pack::write(manifest_text, std::move(inputs), merr)
                                     : pack::write_v2(manifest_text, plugin_registry, std::move(inputs), merr);
  if (!packed) return report({"E_ASSETS", merr, "", kConfig}, json_out);

  // 3. Runtime from the store (lockfile first).
  auto st = store::Store::open(err);
  if (!st) return report(err, json_out);
  auto lock = store::read_lockfile(*dir, err);
  if (!lock) return report(err, json_out);
  const store::LockEntry *locked = nullptr;
  store::ArtifactId id = store::resolve_id(*lock, "runtime", target, "release", std::nullopt, a->get("--profile"), &locked);
  for (const auto &pi : plugin_infos) {
    if (plugin::compare_versions(pi.min_runtime, id.version) > 0)
      return report({"E_UNSUPPORTED",
                     "plugin \"" + pi.name + "\" requires runtime " + pi.min_runtime + ", selected runtime is " + id.version,
                     "fetch a newer runtime or lower minRuntime in tureen-plugin.json", kEnvironment}, json_out);
  }
  if (!json_out) ui::step(3, 4, "runtime: " + id.label());
  Error origin_err;
  auto origin = store::resolve_origin(*a, origin_err);
  Error e = origin_err;
  Value fetch = Value::object();
  auto art = store::ensure(*st, id, origin, a->has("--offline"), e, &fetch);
  if (!art) return report(e, json_out);
  // ADR 0012: the lock stays authoritative; say when it is behind or ahead
  // of the runtime this CLI ships.
  const std::string locked_version = locked ? locked->id.version : std::string();
  const bool lock_differs = locked && locked_version != cli::version();
  if (locked && locked->manifest != art->hash)
    return report({"E_LOCK_MISMATCH", id.label() + ": the signed manifest differs from the one in tureen.lock",
                   "if the release was re-signed on purpose, delete the entry from tureen.lock", kVerification},
                  json_out);
  std::string exe_name = os == "windows" ? "tureen-runtime.exe" : "tureen-runtime";
  const store::FileRef *rt = art->file(exe_name);
  if (!rt)
    return report({"E_MANIFEST", id.label() + " has no " + exe_name, "", kVerification}, json_out);

  // 4. Stage and package.
  if (!json_out) ui::step(4, 4, "package: " + format + " for " + target);
  std::string slug = slug_of(*m);
  std::string parent = join_path(*dir, ".tureen/build");
  std::error_code ec;
  fs::create_directories(parent, ec);
  std::string stage = join_path(parent, target + "-XXXXXX");
  if (ec || !make_temp_dir(stage.data())) return report({"E_IO", "cannot create staging directory", "", kFailure}, json_out);
  struct Cleanup {
    const std::string &path;
    ~Cleanup() { std::error_code ignored; fs::remove_all(path, ignored); }
  } cleanup{stage};
  std::string top, exe_rel, pack_rel;
  macos_build::AppLayout mac_layout;
  if (os == "macos") {
    mac_layout = macos_build::app_layout(*m, slug);
    top = mac_layout.top;
    exe_rel = mac_layout.exe_rel;
    pack_rel = mac_layout.pack_rel;
  } else {
    top = slug;
    exe_rel = top + "/" + slug + (os == "windows" ? ".exe" : "");
    pack_rel = top + "/" + slug + ".tpak";
  }
  if (os == "macos") {
    // Materialize the verified runtime and notices next to the stage, then
    // stage the complete bundle through the shared testable helper.
    const std::string runtime_tmp = join_path(stage, ".runtime.tmp");
    if (!st->materialize(*rt, runtime_tmp, e)) return report(e, json_out);
    std::string notices;
    if (const store::FileRef *n = art->file("THIRD_PARTY_NOTICES.txt")) {
      const std::string notices_tmp = join_path(stage, ".notices.tmp");
      if (!st->materialize(*n, notices_tmp, e)) return report(e, json_out);
      auto notice_text = read_file(notices_tmp, 1u << 20);
      if (!notice_text) return report({"E_IO", "cannot read THIRD_PARTY_NOTICES.txt", "", kFailure}, json_out);
      notices = std::move(*notice_text);
      fs::remove(notices_tmp, ec);
    }
    Error staging;
    if (!macos_build::stage_app(*m, *dir, stage, mac_layout, runtime_tmp, *packed, notices, staging))
      return report(staging, json_out);
    fs::remove(runtime_tmp, ec);
  } else {
    fs::create_directories(fs::path(join_path(stage, exe_rel)).parent_path(), ec);
    fs::create_directories(fs::path(join_path(stage, pack_rel)).parent_path(), ec);
    if (!st->materialize(*rt, join_path(stage, exe_rel), e)) return report(e, json_out);
    // Third-party notices shipped with the runtime travel with every app.
    if (const store::FileRef *n = art->file("THIRD_PARTY_NOTICES.txt")) {
      std::string rel = top + "/THIRD_PARTY_NOTICES.txt";
      if (!st->materialize(*n, join_path(stage, rel), e)) return report(e, json_out);
    }
    if (!write_file(join_path(stage, pack_rel), *packed))
      return report({"E_IO", "cannot write the asset pack", "", kFailure}, json_out);
    // Bundle entries: executables next to the staged executable, resources
    // under the app root.
    const std::string exe_dir_rel = fs::path(exe_rel).parent_path().generic_string();
    if (!stage_bundle(*m, *dir, stage, exe_dir_rel, top, false, merr))
      return report({"E_BUNDLE", merr, "check bundle paths in tureen.json", kConfig}, json_out);
  }
  // Sidecar extension binaries live under sidecars/<plugin>/ in the runtime
  // executable directory (Contents/MacOS on macOS). Re-check the staged bytes.
  if (!plugin_infos.empty()) {
    std::string exe_dir_rel = fs::path(exe_rel).parent_path().generic_string();
    if (!stage_plugin_binaries(plugin_infos, stage, exe_dir_rel, err)) return report(err, json_out);
  }
  bool signed_ok = false;
  int codesign_binaries = 0, codesign_bundles = 0;
  if (codesign_identity) {
    if (!which("codesign"))
      return report({"E_UNSUPPORTED", "codesign was not found on PATH", "", kEnvironment}, json_out);
    std::string sign_error;
    if (!macos_build::codesign_app(join_path(stage, top), *codesign_identity, codesign_binaries, codesign_bundles,
                                   sign_error))
      return report({"E_SIGN_FAILED", sign_error, "", kFailure}, json_out);
    signed_ok = true;
  }
  if (auto sign = a->get("--sign-command")) {
    std::string exe_dir_rel = fs::path(exe_rel).parent_path().generic_string();
    auto targets = build_sign_targets(stage, os == "macos" ? top : exe_rel, exe_dir_rel, plugin_infos);
    for (const auto &t : targets) {
      std::vector<std::string> env_add{"TUREEN_SIGN_TARGET=" + target};
      if (!t.second.empty()) env_add.push_back("TUREEN_SIGN_PLUGIN=" + t.second);
#if defined(_WIN32)
      int rc = run_shell(*sign, stage, {t.first}, env_add);
#else
      int rc = run_shell(*sign + " \"$1\"", stage, {t.first}, env_add);
#endif
      if (rc != 0)
        return report({"E_SIGN_FAILED", "--sign-command failed (exit " + std::to_string(rc) + ")", "", kFailure},
                      json_out);
    }
    signed_ok = true;
  }
  // Read the stage back (a signer may have changed files) in a fixed order.
  // Notarization of `app` packages calls this twice: once for the zip that is
  // submitted, and again after the ticket is stapled into the staged bundle.
  auto build_archive = [&](Error &failure) -> std::optional<std::string> {
    std::vector<ArchiveEntry> entries;
    std::error_code e2;
    for (auto it = fs::recursive_directory_iterator(stage, e2); !e2 && it != fs::recursive_directory_iterator();
         it.increment(e2)) {
      std::error_code e3;
      std::string rel = fs::relative(it->path(), stage, e3).generic_string();
      if (it->is_symlink(e3)) {
        failure = {"E_SIGN_FAILED", "the signing step left a symbolic link: " + rel, "", kFailure};
        return std::nullopt;
      }
      if (it->is_directory(e3)) {
        entries.push_back({rel + "/", {}, false});
      } else if (it->is_regular_file(e3)) {
        if (native) continue;  // the format tool reads the signed files directly
        auto data = read_file(it->path().string(), 1u << 30);
        if (!data) {
          failure = {"E_IO", "cannot read " + rel, "", kFailure};
          return std::nullopt;
        }
#if defined(_WIN32)
        entries.push_back({rel, std::move(*data), rel == exe_rel});  // no mode bits to carry over
#else
        struct stat sb {};
        ::stat(it->path().c_str(), &sb);
        entries.push_back({rel, std::move(*data), rel == exe_rel || (sb.st_mode & 0100)});
#endif
      }
    }
    if (e2) {
      failure = {"E_IO", "cannot enumerate build stage", "", kFailure};
      return std::nullopt;
    }
    uint64_t mtime = 0;
    if (const char *sde = std::getenv("SOURCE_DATE_EPOCH"); sde && *sde) mtime = std::strtoull(sde, nullptr, 10);
    if (native) {
      const char *tool = format == "deb" ? "dpkg-deb" : format == "rpm" ? "rpmbuild"
                        : format == "nsis" ? "makensis" : format == "msi" ? "wixl" : "mksquashfs";
      if (!which(tool)) {
        failure = {"E_PACKAGE_TOOL", std::string("missing ") + tool, "", kEnvironment};
        return std::nullopt;
      }
      std::string script(tureen_package_sh_len, '\0');
      std::memcpy(script.data(), &tureen_package_sh[0], script.size());
      if (run_shell(script, stage, {format, slug, version, target.substr(target.find('-') + 1), m->app.id}, {}) != 0) {
        failure = {"E_PACKAGE", format + " packager failed; see stderr", "", kFailure};
        return std::nullopt;
      }
      auto archive = read_file(join_path(stage, "package.out"), 1u << 30);
      if (!archive) failure = {"E_IO", "cannot read package output", "", kFailure};
      return archive;
    }
    std::string error;
    auto archive = format == "tar.gz" ? tar_gz(std::move(entries), mtime, error) : zip(std::move(entries), error);
    if (!archive) failure = {"E_PACKAGE", error, "", kFailure};
    return archive;
  };
  fs::create_directories(out_dir, ec);
  std::string ext = format == "app" ? ".zip" : format == "nsis" ? ".exe" :
                    format == "appimage" ? ".AppImage" : "." + format;
  std::string artifact = join_path(out_dir, slug + "-" + m->app.version + "-" + target + ext);
  std::string publish_dir = join_path(out_dir, ".tureen-package-XXXXXX");
  if (ec || !make_temp_dir(publish_dir.data()))
    return report({"E_IO", "cannot stage output in " + out_dir, "", kFailure}, json_out);
  Cleanup publish_cleanup{publish_dir};
  std::string tmp = join_path(publish_dir, format == "dmg" ? "artifact.dmg" : "artifact");
  uint64_t artifact_bytes = 0;
  std::string artifact_hash;
  if (format == "dmg") {
    std::string volume = top;
    if (volume.size() > 4 && volume.compare(volume.size() - 4, 4, ".app") == 0) volume.resize(volume.size() - 4);
    if (volume.size() > 63) volume.resize(63);
    std::string derr;
    if (!macos_build::make_dmg(join_path(stage, top), volume, tmp, derr))
      return report({"E_PACKAGE", derr, "", kFailure}, json_out);
    if (notary_profile) {
      if (!macos_build::notarize(tmp, *notary_profile, derr))
        return report({"E_SIGN_FAILED", derr, "", kFailure}, json_out);
      if (!macos_build::staple(tmp, derr))
        return report({"E_SIGN_FAILED", derr, "", kFailure}, json_out);
    }
    if (!replace_file(tmp, artifact))
      return report({"E_IO", "cannot write " + artifact, "", kFailure}, json_out);
    auto data = read_file(artifact, 8ull << 30);
    if (!data) return report({"E_IO", "cannot read " + artifact, "", kFailure}, json_out);
    artifact_bytes = data->size();
    artifact_hash = store::blake3_hex(*data);
  } else {
    Error failure;
    auto archive = build_archive(failure);
    if (!archive) return report(failure, json_out);
    if (notary_profile) {
      // Submit the zip a user would download, staple the staged app, then
      // rebuild the archive so it contains the stapled bundle.
      if (!write_file(tmp, *archive))
        return report({"E_IO", "cannot write the notarization upload", "", kFailure}, json_out);
      std::string nerr;
      if (!macos_build::notarize(tmp, *notary_profile, nerr))
        return report({"E_SIGN_FAILED", nerr, "", kFailure}, json_out);
      if (!macos_build::staple(join_path(stage, top), nerr))
        return report({"E_SIGN_FAILED", nerr, "", kFailure}, json_out);
      archive = build_archive(failure);
      if (!archive) return report(failure, json_out);
    }
    bool written = write_file(tmp, *archive);
#if !defined(_WIN32)
    if (written && format == "appimage") written = ::chmod(tmp.c_str(), 0755) == 0;
#endif
    if (!written || !replace_file(tmp, artifact))
      return report({"E_IO", "cannot write " + artifact, "", kFailure}, json_out);
    artifact_bytes = archive->size();
    artifact_hash = store::blake3_hex(*archive);
  }
  if (!store::lock_artifact(*st, *dir, *art, e, !supplied)) return report(e, json_out);
  // The archive is the output; the staging copy (a runtime copy) goes away.
  fs::remove_all(stage, ec);
  int64_t pkg_ms = mono_ms() - p0;

  if (json_out) {
    Value v = Value::object();
    v.set("artifact", Value::string(artifact));
    v.set("format", Value::string(format));
    v.set("target", Value::string(target));
    v.set("bytes", Value::number(static_cast<int64_t>(artifact_bytes)));
    v.set("blake3", Value::string(artifact_hash));
    Value r = Value::object();
    r.set("version", Value::string(art->id.version));
    r.set("profile", Value::string(art->id.profile));
    r.set("manifest", Value::string(art->hash));
    for (const auto &f : fetch.fields()) r.set(f.first, f.second);
    v.set("runtime", std::move(r));
    if (lock_differs) {
      Value l = Value::object();
      l.set("runtimeVersion", Value::string(locked_version));
      l.set("cliVersion", Value::string(cli::version()));
      v.set("lock", std::move(l));
    }
    Value as = Value::object();
    as.set("files", Value::number(static_cast<int64_t>(asset_count)));
    as.set("bytes", Value::number(static_cast<int64_t>(raw_bytes)));
    as.set("packBytes", Value::number(static_cast<int64_t>(packed->size())));
    v.set("assets", std::move(as));
    if (!m->bundle.external_bin.empty() || !m->bundle.resources.empty() || !m->bundle.icon.empty()) {
      Value b = Value::object();
      Value bins = Value::array();
      for (const auto &x : m->bundle.external_bin) bins.push(Value::string(x));
      b.set("externalBin", std::move(bins));
      Value res = Value::array();
      for (const auto &x : m->bundle.resources) res.push(Value::string(x));
      b.set("resources", std::move(res));
      if (!m->bundle.icon.empty()) b.set("icon", Value::string(m->bundle.icon));
      v.set("bundle", std::move(b));
    }
    if (!plugin_infos.empty()) {
      Value pl = Value::array();
      for (const auto &pi : plugin_infos) {
        Value pv = Value::object();
        pv.set("name", Value::string(pi.name));
        pv.set("version", Value::string(pi.version));
        pv.set("binary", Value::string(pi.binary_rel));
        pv.set("bytes", Value::number(static_cast<int64_t>(pi.size)));
        pv.set("blake3", Value::string(pi.blake3));
        pl.push(std::move(pv));
      }
      v.set("plugins", std::move(pl));
    }
    v.set("signed", Value::boolean(signed_ok));
    if (codesign_identity || a->has("--sign-command") || notary_profile)
      v.set("signing", macos_build::signing_report(
                           codesign_identity.has_value(), codesign_identity.value_or(std::string()),
                           codesign_binaries, codesign_bundles, a->has("--sign-command"),
                           notary_profile.has_value(), notary_profile.value_or(std::string())));
    Value t = Value::object();
    t.set("frontendMs", Value::number(fe_ms));
    t.set("packageMs", Value::number(pkg_ms));
    t.set("totalMs", Value::number(mono_ms() - t0));
    v.set("timing", std::move(t));
    print_ok(v);
  } else {
    std::printf("%s (%s, %zu assets, runtime %s, %lld ms without the frontend build)\n", artifact.c_str(),
                store::format_size(artifact_bytes).c_str(), asset_count, art->id.version.c_str(),
                static_cast<long long>(pkg_ms));
    if (lock_differs)
      std::printf("note: tureen.lock pins runtime %s; this CLI ships runtime %s. To take it, remove the runtime\n"
                  "      entries from tureen.lock and build again.\n",
                  locked_version.c_str(), cli::version());
  }
  return kOk;
}

int build_main(const std::vector<std::string> &args) { return build_impl(args, nullptr); }
int build_from_worker_files(const std::vector<std::string> &args, const WorkerFiles &assets) {
  return build_impl(args, &assets);
}

}  // namespace tureen::cli
