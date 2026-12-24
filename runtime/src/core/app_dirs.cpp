// Well-known directories of an app and the scope variables built from them.
#include "app_dirs.h"

#include <array>
#include <cstdlib>
#include <cstring>
#include <fstream>

#if defined(_WIN32)
#include <windows.h>
#include <shlobj.h>
#include <knownfolders.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#include <climits>
#else
#include <unistd.h>
#include <climits>
#endif

namespace tureen {

std::string env_utf8(const char *name) {
#if defined(_WIN32)
  // Read the wide environment so non-ASCII paths survive.
  std::wstring wname(name, name + std::strlen(name));
  DWORD n = GetEnvironmentVariableW(wname.c_str(), nullptr, 0);
  if (n == 0) return {};
  std::wstring w(n, L'\0');
  n = GetEnvironmentVariableW(wname.c_str(), w.data(), n);
  w.resize(n);
  int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
  std::string out(static_cast<size_t>(len), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
  return out;
#else
  const char *v = std::getenv(name);
  return v ? std::string(v) : std::string();
#endif
}

namespace {

std::string join(const std::string &a, const std::string &b) {
  if (a.empty()) return {};
#if defined(_WIN32)
  return a + "\\" + b;
#else
  return a + "/" + b;
#endif
}

#if !defined(_WIN32)
// Absolute paths only: XDG says relative values must be ignored.
std::string abs_or(const std::string &v, const std::string &fallback) {
  return !v.empty() && v[0] == '/' ? v : fallback;
}
#endif

#if defined(_WIN32)
std::string known_folder(REFKNOWNFOLDERID id) {
  PWSTR p = nullptr;
  std::string out;
  if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &p)) && p) {
    int len = WideCharToMultiByte(CP_UTF8, 0, p, -1, nullptr, 0, nullptr, nullptr);
    if (len > 1) {
      out.resize(static_cast<size_t>(len - 1));
      WideCharToMultiByte(CP_UTF8, 0, p, -1, out.data(), len, nullptr, nullptr);
    }
  }
  CoTaskMemFree(p);
  return out;
}
#elif !defined(__APPLE__)
// XDG user directories from $XDG_CONFIG_HOME/user-dirs.dirs, for example
// XDG_DOCUMENTS_DIR="$HOME/Documents". Only "$HOME/..." and absolute
// values are accepted, as in xdg-user-dirs.
std::string xdg_user_dir(const std::string &config, const std::string &home, const char *key, const char *fallback) {
  std::ifstream f(config + "/user-dirs.dirs");
  std::string line, prefix = std::string(key) + "=\"";
  while (std::getline(f, line)) {
    if (line.rfind(prefix, 0) != 0 || line.size() < prefix.size() + 1 || line.back() != '"') continue;
    std::string v = line.substr(prefix.size(), line.size() - prefix.size() - 1);
    if (v.rfind("$HOME/", 0) == 0) return home.empty() ? std::string() : home + v.substr(5);
    if (!v.empty() && v[0] == '/') return v;
  }
  return join(home, fallback);
}
#endif

std::string executable_dir() {
#if defined(_WIN32)
  std::wstring buf(32768, L'\0');
  DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
  if (n == 0 || n >= buf.size()) return {};
  buf.resize(n);
  size_t slash = buf.find_last_of(L"\\/");
  if (slash != std::wstring::npos) buf.resize(slash);
  int len = WideCharToMultiByte(CP_UTF8, 0, buf.c_str(), static_cast<int>(buf.size()), nullptr, 0, nullptr, nullptr);
  std::string out(static_cast<size_t>(len), '\0');
  WideCharToMultiByte(CP_UTF8, 0, buf.c_str(), static_cast<int>(buf.size()), out.data(), len, nullptr, nullptr);
  return out;
#elif defined(__APPLE__)
  std::array<char, PATH_MAX> buf, real;
  uint32_t size = static_cast<uint32_t>(buf.size());
  if (_NSGetExecutablePath(buf.data(), &size) != 0) return {};
  std::string p = realpath(buf.data(), real.data()) ? real.data() : buf.data();
  p.resize(p.find_last_of('/'));
  return p;
#else
  std::array<char, PATH_MAX> buf;
  ssize_t n = readlink("/proc/self/exe", buf.data(), buf.size() - 1);
  if (n <= 0) return {};
  std::string p(buf.data(), static_cast<size_t>(n));
  return p.substr(0, p.find_last_of('/'));
#endif
}

}  // namespace

std::string resource_dir_from(const std::string &dir) {
  // Inside a bundle the resources live in Contents/Resources, next to the
  // executable's Contents/MacOS. The rule is a string suffix so the mapping
  // is testable on every host; other paths keep the executable directory.
  const std::string macos = "/Contents/MacOS";
  if (dir.size() > macos.size() && dir.compare(dir.size() - macos.size(), macos.size(), macos) == 0)
    return dir.substr(0, dir.size() - macos.size()) + "/Contents/Resources";
  return dir;
}

AppDirs resolve_app_dirs(const std::string &id) {
  AppDirs d;
#if defined(_WIN32)
  std::string roaming = known_folder(FOLDERID_RoamingAppData), local = known_folder(FOLDERID_LocalAppData);
  d.home = known_folder(FOLDERID_Profile);
  d.app_data = join(roaming, id);
  d.app_config = join(roaming, id);
  d.app_cache = join(local, id);
  d.app_log = join(d.app_cache, "logs");
  d.document = known_folder(FOLDERID_Documents);
  d.download = known_folder(FOLDERID_Downloads);
  std::array<wchar_t, MAX_PATH + 2> tmp;
  DWORD n = GetTempPathW(static_cast<DWORD>(tmp.size()), tmp.data());
  if (n > 0 && n < tmp.size()) {
    std::wstring w(tmp.data(), n);
    while (w.size() > 3 && (w.back() == L'\\' || w.back() == L'/')) w.pop_back();
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    d.temp.resize(static_cast<size_t>(len));
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), d.temp.data(), len, nullptr, nullptr);
  }
#elif defined(__APPLE__)
  d.home = abs_or(env_utf8("HOME"), "");
  std::string lib = join(d.home, "Library");
  d.app_data = join(join(lib, "Application Support"), id);
  d.app_config = d.app_data;
  d.app_cache = join(join(lib, "Caches"), id);
  d.app_log = join(join(lib, "Logs"), id);
  d.document = join(d.home, "Documents");
  d.download = join(d.home, "Downloads");
  d.temp = abs_or(env_utf8("TMPDIR"), "/tmp");
  while (d.temp.size() > 1 && d.temp.back() == '/') d.temp.pop_back();
#else
  d.home = abs_or(env_utf8("HOME"), "");
  std::string data = abs_or(env_utf8("XDG_DATA_HOME"), join(d.home, ".local/share"));
  std::string config = abs_or(env_utf8("XDG_CONFIG_HOME"), join(d.home, ".config"));
  std::string cache = abs_or(env_utf8("XDG_CACHE_HOME"), join(d.home, ".cache"));
  d.app_data = join(data, id);
  d.app_config = join(config, id);
  d.app_cache = join(cache, id);
  d.app_log = join(d.app_data, "logs");
  d.document = config.empty() ? std::string() : xdg_user_dir(config, d.home, "XDG_DOCUMENTS_DIR", "Documents");
  d.download = config.empty() ? std::string() : xdg_user_dir(config, d.home, "XDG_DOWNLOAD_DIR", "Downloads");
  d.temp = abs_or(env_utf8("TMPDIR"), "/tmp");
  while (d.temp.size() > 1 && d.temp.back() == '/') d.temp.pop_back();
#endif
  d.executable = executable_dir();
  d.resource = resource_dir_from(d.executable);
  return d;
}

std::map<std::string, std::string> scope_variables(const AppDirs &d) {
  std::map<std::string, std::string> v;
  auto put = [&](const char *k, const std::string &p) {
    if (!p.empty()) v[k] = p;
  };
  put("$APPDATA", d.app_data);
  put("$APPCONFIG", d.app_config);
  put("$APPCACHE", d.app_cache);
  put("$APPLOG", d.app_log);
  put("$HOME", d.home);
  put("$TEMP", d.temp);
  put("$RESOURCE", d.resource);
  put("$EXEDIR", d.executable);
  put("$DOCUMENT", d.document);
  put("$DOWNLOAD", d.download);
  return v;
}

}  // namespace tureen
