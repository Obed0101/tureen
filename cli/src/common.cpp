#include "common.h"
#include "../../runtime/src/safety/checked.h"

#include "ui.h"

#include <cctype>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>

#if defined(_WIN32)
#include <direct.h>
#include <io.h>
#include <sys/stat.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
extern char **environ;
#endif

namespace tureen::cli {

const char *version() { return "0.6.0"; }

std::vector<std::string> command_args(int argc, char **argv) {
  if (argc <= 1) return {};
  // SAFETY: both entry points pass main's original argc and argv. The
  // first argc entries are live strings; the null terminator is excluded.
  TUREEN_UNSAFE_BEGIN("process argument vector");
  auto all = safety::Span<char *const>::from_raw(argv, static_cast<size_t>(argc));
  TUREEN_UNSAFE_END();
  auto args = safety::subspan(all, 1, all.size() - 1);
  return std::vector<std::string>(args.begin(), args.end());
}

namespace {
std::string g_command;
}

void set_command(const std::string &name) { g_command = name; }

int report(const Error &e0, bool json_out) {
  Error e = e0;
  if (e.fix.empty() && e.code == "E_USAGE" && !g_command.empty())
    e.fix = "run `tureen " + g_command + " --help`";
  if (e.fix.empty()) e.fix = ui::default_fix(e.code);
  std::string docs = ui::docs_url(e.code);
  if (json_out) {
    json::Value err = json::Value::object();
    err.set("code", json::Value::string(e.code));
    err.set("message", json::Value::string(e.message));
    json::Value fix = json::Value::array();
    if (!e.fix.empty()) fix.push(json::Value::string(e.fix));
    err.set("fix", std::move(fix));
    err.set("hint", json::Value::string(e.fix));
    err.set("docs", json::Value::string(docs));
    err.set("exit", json::Value::number(e.exit));
    json::Value v = json::Value::object();
    v.set("ok", json::Value::boolean(false));
    v.set("error", std::move(err));
    std::printf("%s\n", json::write(v).c_str());
    std::fflush(stdout);
  } else {
    std::string head = ui::paint(stderr, ui::Style::Red, "error[" + e.code + "]");
    std::fprintf(stderr, "%s: %s\n", head.c_str(), e.message.c_str());
    if (!e.fix.empty()) std::fprintf(stderr, "  %s   %s\n", ui::paint(stderr, ui::Style::Bold, "fix:").c_str(), e.fix.c_str());
    std::fprintf(stderr, "  %s  %s\n", ui::paint(stderr, ui::Style::Dim, "docs:").c_str(), docs.c_str());
  }
  return e.exit;
}

void print_ok(const json::Value &v) {
  json::Value out = json::Value::object();
  out.set("ok", json::Value::boolean(true));
  if (v.is_object())
    for (const auto &f : v.fields()) if (f.first != "ok") out.set(f.first, f.second);
  std::printf("%s\n", json::write(out).c_str());
  std::fflush(stdout);
}

int64_t now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::string iso_now() {
  int64_t ms = now_ms();
  std::time_t t = static_cast<std::time_t>(ms / 1000);
  std::tm tm{};
#if defined(_WIN32)
  gmtime_s(&tm, &t);
#else
  gmtime_r(&t, &tm);
#endif
  std::array<char, 96> buf{};  // large enough for any int values
  std::snprintf(buf.data(), buf.size(), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                tm.tm_hour, tm.tm_min, tm.tm_sec, static_cast<int>(ms % 1000));
  return buf.data();
}

bool Args::has(const std::string &name) const {
  for (const auto &o : options)
    if (o.first == name) return true;
  return false;
}

std::optional<std::string> Args::get(const std::string &name) const {
  for (auto it = options.rbegin(); it != options.rend(); ++it)
    if (it->first == name) return it->second;
  return std::nullopt;
}

std::optional<Args> parse_args(const std::vector<std::string> &argv, const std::vector<std::string> &flags,
                               const std::vector<std::string> &valued, std::string &error) {
  Args a;
  auto in = [](const std::vector<std::string> &l, const std::string &s) {
    for (const auto &x : l)
      if (x == s) return true;
    return false;
  };
  bool rest = false;
  for (size_t i = 0; i < argv.size(); i++) {
    const std::string &k = argv[i];
    if (rest || k.size() < 2 || k[0] != '-' || (k.size() > 1 && k[1] != '-' && k != "-h")) {
      a.positional.push_back(k);
      continue;
    }
    if (k == "--") {
      rest = true;
      continue;
    }
    std::string name = k, value;
    bool inline_value = false;
    size_t eq = k.find('=');
    if (eq != std::string::npos) {
      name = k.substr(0, eq);
      value = k.substr(eq + 1);
      inline_value = true;
    }
    if (name == "-h") name = "--help";
    if (in(flags, name) && !inline_value) {
      a.options.emplace_back(name, "");
    } else if (in(valued, name)) {
      if (!inline_value) {
        if (i + 1 >= argv.size()) {
          error = name + " needs a value";
          return std::nullopt;
        }
        value = argv[++i];
      }
      a.options.emplace_back(name, value);
    } else {
      error = "unknown option " + name;
      std::vector<std::string> known = flags;
      known.insert(known.end(), valued.begin(), valued.end());
      std::string close_match = ui::suggest(name, known);
      if (!close_match.empty()) error += " (did you mean " + close_match + "?)";
      return std::nullopt;
    }
  }
  return a;
}

std::optional<std::string> read_file(const std::string &path, size_t max) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return std::nullopt;
  std::string s;
  std::array<char, 16384> buf;
  while (f) {
    f.read(buf.data(), static_cast<std::streamsize>(buf.size()));
    size_t n = static_cast<size_t>(f.gcount());
    if (n > max - s.size()) return std::nullopt;
    s.append(buf.data(), n);
  }
  if (!f.eof() || f.bad()) return std::nullopt;
  return s;
}

bool write_file(const std::string &path, const std::string &data, bool exclusive) {
#if defined(_WIN32)
  if (exclusive && is_file(path)) return false;
  std::ofstream f(path, std::ios::binary | std::ios::trunc);
  if (!f) return false;
  f << data;
  return static_cast<bool>(f);
#else
  int fl = O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW | (exclusive ? O_EXCL : O_TRUNC);
  int fd = ::open(path.c_str(), fl, 0644);
  if (fd < 0) return false;
  size_t off = 0;
  while (off < data.size()) {
    ssize_t n = ::write(fd, &data[off], data.size() - off);
    if (n <= 0) {
      ::close(fd);
      return false;
    }
    off += static_cast<size_t>(n);
  }
  return ::close(fd) == 0;
#endif
}

bool is_dir(const std::string &p) {
  struct stat st {};
  return ::stat(p.c_str(), &st) == 0 && (st.st_mode & S_IFMT) == S_IFDIR;
}

bool is_file(const std::string &p) {
  struct stat st {};
  return ::stat(p.c_str(), &st) == 0 && (st.st_mode & S_IFMT) == S_IFREG;
}

std::string join_path(const std::string &a, const std::string &b) {
  if (a.empty()) return b;
#if defined(_WIN32)
  if (a.back() == '/' || a.back() == '\\') return a + b;
  return a + "\\" + b;
#else
  if (a.back() == '/') return a + b;
  return a + "/" + b;
#endif
}

std::optional<std::string> real_path(const std::string &p) {
#if defined(_WIN32)
  char buf[MAX_PATH * 4];
  DWORD n = GetFullPathNameA(p.c_str(), sizeof buf, buf, nullptr);
  if (n == 0 || n >= sizeof buf) return std::nullopt;
  return std::string(buf, n);
#else
  std::array<char, PATH_MAX> buf;
  if (!::realpath(p.c_str(), buf.data())) return std::nullopt;
  return std::string(buf.data());
#endif
}

std::string self_exe() {
#if defined(_WIN32)
  char buf[MAX_PATH * 4];
  DWORD n = GetModuleFileNameA(nullptr, buf, sizeof buf);
  return n ? std::string(buf, n) : std::string();
#elif defined(__APPLE__)
  uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  std::string path(size, '\0');
  if (_NSGetExecutablePath(path.data(), &size) != 0) return {};
  char real[PATH_MAX];
  return ::realpath(path.c_str(), real) ? std::string(real) : std::string(path.c_str());
#else
  std::array<char, PATH_MAX> buf;
  ssize_t n = ::readlink("/proc/self/exe", buf.data(), buf.size() - 1);
  return n > 0 ? std::string(buf.data(), static_cast<size_t>(n)) : std::string();
#endif
}

std::optional<std::string> find_project(const std::string &start) {
  auto r = real_path(start);
  if (!r) return std::nullopt;
  std::string dir = *r;
  for (;;) {
    if (is_file(join_path(dir, "tureen.json"))) return dir;
    size_t slash = dir.find_last_of("/\\");
    if (slash == std::string::npos || dir.size() <= 1) return std::nullopt;
    std::string up = slash == 0 ? "/" : dir.substr(0, slash);
    if (up == dir) return std::nullopt;
    dir = up;
  }
}

std::optional<std::string> project_from(const Args &a, Error &err) {
  std::string start = a.get("--project").value_or(".");
  auto p = find_project(start);
  if (!p) {
    err = {"E_NO_PROJECT", "no tureen.json in " + start + " or its parents", "run `tureen create <dir>` or pass --project",
           kConfig};
  }
  return p;
}

std::optional<std::string> which(const std::string &name) {
  const char *path = std::getenv("PATH");
  if (!path) return std::nullopt;
#if defined(_WIN32)
  const char sep = ';';
  const char *exts[] = {".exe", ".cmd", ".bat", ""};
#else
  const char sep = ':';
  constexpr std::array exts = {""};
#endif
  std::string p(path);
  size_t start = 0;
  while (start <= p.size()) {
    size_t end = p.find(sep, start);
    if (end == std::string::npos) end = p.size();
    std::string dir = p.substr(start, end - start);
    if (!dir.empty())
      for (const char *e : exts) {
        std::string c = join_path(dir, name + e);
#if defined(_WIN32)
        if (is_file(c)) return c;
#else
        if (is_file(c) && ::access(c.c_str(), X_OK) == 0) return c;
#endif
      }
    start = end + 1;
  }
  return std::nullopt;
}

#if defined(_WIN32)
namespace {

// Command-line quoting understood by the Microsoft C runtime.
std::string win_quote(const std::string &a) {
  if (!a.empty() && a.find_first_of(" \t\n\v\"") == std::string::npos) return a;
  std::string out = "\"";
  size_t slashes = 0;
  for (char c : a) {
    if (c == '\\') {
      slashes++;
      continue;
    }
    out.append(c == '"' ? slashes * 2 + 1 : slashes, '\\');
    slashes = 0;
    out += c;
  }
  out.append(slashes * 2, '\\');
  return out + "\"";
}

// CreateProcess that hands the child only `inherit`.
bool win_create(const std::string &app, const std::string &cmdline, const std::string &cwd, DWORD flags, HANDLE in,
                HANDLE out, HANDLE err, std::vector<HANDLE> inherit, PROCESS_INFORMATION &pi) {
  SIZE_T size = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
  std::string attrs(size, '\0');
  auto *list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrs.data());
  if (!InitializeProcThreadAttributeList(list, 1, 0, &size)) return false;
  bool ok = UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit.data(),
                                      inherit.size() * sizeof(HANDLE), nullptr, nullptr) != 0;
  STARTUPINFOEXA si{};
  si.StartupInfo.cb = sizeof si;
  si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  si.StartupInfo.hStdInput = in;
  si.StartupInfo.hStdOutput = out;
  si.StartupInfo.hStdError = err;
  si.lpAttributeList = list;
  std::string cl = cmdline;
  ok = ok && CreateProcessA(app.c_str(), cl.data(), nullptr, nullptr, TRUE, flags | EXTENDED_STARTUPINFO_PRESENT,
                            nullptr, cwd.empty() ? nullptr : cwd.c_str(), &si.StartupInfo, &pi) != 0;
  DeleteProcThreadAttributeList(list);
  return ok;
}

}  // namespace
#endif

bool same_path(const std::string &a, const std::string &b) {
#if defined(_WIN32)
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); i++) {
    auto x = static_cast<unsigned char>(a[i] == '/' ? '\\' : a[i]);
    auto y = static_cast<unsigned char>(b[i] == '/' ? '\\' : b[i]);
    if (std::tolower(x) != std::tolower(y)) return false;
  }
  return true;
#else
  return a == b;
#endif
}

bool replace_file(const std::string &from, const std::string &to) {
#if defined(_WIN32)
  return MoveFileExA(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
#else
  return ::rename(from.c_str(), to.c_str()) == 0;
#endif
}

int run_capture(const std::vector<std::string> &argv, std::string &out, int timeout_ms, bool merge,
                const std::string &cwd) {
#if defined(_WIN32)
  if (argv.empty()) return -1;
  std::string app = argv[0];
  if (app.find_first_of("/\\") == std::string::npos) {
    auto found = which(app);
    if (!found) return -1;
    app = *found;
  }
  std::string cmdline;
  for (size_t i = 0; i < argv.size(); i++) cmdline += (i ? " " : "") + win_quote(i ? argv[i] : app);
  std::string ext = app.size() > 4 ? app.substr(app.size() - 4) : "";
  for (auto &c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  bool script = ext == ".cmd" || ext == ".bat";
  std::string shell;
  if (script) {  // batch files run through cmd.exe
    char sys[MAX_PATH];
    UINT n = GetSystemDirectoryA(sys, MAX_PATH);
    if (!n || n >= MAX_PATH) return -1;
    shell = std::string(sys, n) + "\\cmd.exe";
    cmdline = "cmd.exe /d /s /c \"" + cmdline + "\"";
  }
  SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
  HANDLE rd = nullptr, wr = nullptr;
  if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;
  SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
  HANDLE nul = CreateFileA("NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                           OPEN_EXISTING, 0, nullptr);
  PROCESS_INFORMATION pi{};
  bool ok = nul != INVALID_HANDLE_VALUE &&
            win_create(script ? shell : app, cmdline, cwd, CREATE_NO_WINDOW, nul, wr, merge ? wr : nul, {nul, wr}, pi);
  CloseHandle(wr);
  if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
  if (!ok) {
    CloseHandle(rd);
    return -1;
  }
  CloseHandle(pi.hThread);
  int64_t deadline = now_ms() + timeout_ms;
  char buf[8192];
  bool timed_out = false;
  for (;;) {
    if (now_ms() >= deadline) {
      timed_out = true;
      break;
    }
    DWORD avail = 0;
    if (!PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr)) break;  // the child closed its end
    if (!avail) {
      Sleep(10);
      continue;
    }
    DWORD r = 0;
    if (!ReadFile(rd, buf, sizeof buf, &r, nullptr) || r == 0) break;
    if (out.size() + r > (4u << 20)) {
      timed_out = true;
      out.clear();
      break;
    }
    out.append(buf, r);
  }
  CloseHandle(rd);
  int64_t left = deadline - now_ms();
  if (!timed_out && WaitForSingleObject(pi.hProcess, static_cast<DWORD>(left > 0 ? left : 0)) != WAIT_OBJECT_0)
    timed_out = true;
  if (timed_out) {
    TerminateProcess(pi.hProcess, 1);
    WaitForSingleObject(pi.hProcess, 5000);
  }
  DWORD code = 0;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  return timed_out ? -1 : static_cast<int>(code);
#else
  if (argv.empty()) return -1;
  std::array<int, 2> pipefd{};
  if (::pipe(pipefd.data()) != 0) return -1;
  ::fcntl(pipefd[0], F_SETFD, FD_CLOEXEC);
  ::fcntl(pipefd[1], F_SETFD, FD_CLOEXEC);
  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_adddup2(&fa, pipefd[1], 1);
  if (merge)
    posix_spawn_file_actions_adddup2(&fa, pipefd[1], 2);
  posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
  std::vector<std::string> real = argv;
  if (!cwd.empty()) {
    // posix_spawn_file_actions_addchdir_np is not portable: use a shell.
    std::string cmd = "cd \"$0\" && exec \"$@\"";
    real = {"/bin/sh", "-c", cmd, cwd};
    real.insert(real.end(), argv.begin(), argv.end());
  }
  std::vector<char *> av;
  for (auto &s : real) av.push_back(s.data());
  av.push_back(nullptr);
  pid_t pid = 0;
  int rc = real[0].find('/') == std::string::npos ? posix_spawnp(&pid, av[0], &fa, nullptr, av.data(), environ)
                                                  : posix_spawn(&pid, av[0], &fa, nullptr, av.data(), environ);
  posix_spawn_file_actions_destroy(&fa);
  ::close(pipefd[1]);
  if (rc != 0) {
    ::close(pipefd[0]);
    return -1;
  }
  int64_t deadline = now_ms() + timeout_ms;
  std::array<char, 8192> buf;
  bool timed_out = false;
  for (;;) {
    int64_t left = deadline - now_ms();
    if (left <= 0) {
      timed_out = true;
      break;
    }
    pollfd p{pipefd[0], POLLIN, 0};
    int n = ::poll(&p, 1, static_cast<int>(left));
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) {
      timed_out = n == 0;
      break;
    }
    ssize_t r = ::read(pipefd[0], buf.data(), buf.size());
    if (r < 0 && errno == EINTR) continue;
    if (r <= 0) break;
    if (out.size() + static_cast<size_t>(r) > (4u << 20)) {
      timed_out = true;  // terminate the child instead of waiting on a full pipe
      out.clear();
      break;
    }
    out.append(buf.data(), static_cast<size_t>(r));
  }
  ::close(pipefd[0]);
  if (timed_out) ::kill(pid, SIGKILL);
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  if (timed_out) return -1;
  return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
}

}  // namespace tureen::cli
