// Packaged updates keep the original entry point intact. An update is
// published into one of two slot directories next to the executable
// (.tureen-slot-a, .tureen-slot-b) and becomes a trial. The packaged
// launcher starts a trial once; only the window's first completed page load
// commits it (.tureen-current). Anything else keeps the previous version.
//
// Pointers: on Linux and macOS .tureen-current and .tureen-trial are
// symbolic links whose target is a slot name; the commit point is a
// rename(2) of a symlink. On Windows they are small files holding the slot
// name, replaced with MoveFileExW(MOVEFILE_REPLACE_EXISTING); a symlink needs
// a privilege that normal users lack.
//
// Readiness: the launcher passes the write end of a pipe to the trial
// (`--tureen-trial-start <fd or handle>`); the trial writes one byte 'R'
// after its first page loaded. If the launcher dies first, the trial dies
// too (Linux: PR_SET_PDEATHSIG; Windows: a job object that kills on close;
// macOS: the trial watches its parent with kqueue until it is ready).
#pragma once

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/prctl.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#include <sys/event.h>

#include <atomic>
#include <thread>
#endif
#endif

#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

// Relative, so that every target that includes this header finds it.
#include "../safety/checked.h"

namespace tureen::update {
namespace fs = std::filesystem;
constexpr int kHealthy = 78;
inline constexpr const char *kTrialFlag = "--tureen-trial-start";
// Time a trial has to load its first page. WebView2 and WKWebView can take
// several seconds on a cold start.
constexpr int kTrialSeconds = 30;

// The target names of `tureen build` and the store.
inline const char *target() {
#if defined(_WIN32)
#if defined(_M_ARM64) || defined(__aarch64__)
  return "windows-arm64";
#else
  return "windows-x64";
#endif
#elif defined(__APPLE__)
#if defined(__aarch64__) || defined(__arm64__)
  return "macos-arm64";
#else
  return "macos-x64";
#endif
#elif defined(__x86_64__)
  return "linux-x64";
#elif defined(__aarch64__)
  return "linux-arm64";
#else
  return "linux-unknown";
#endif
}

// ---- untrusted command-line input ----

// A decimal number from untrusted text: digits only (no sign, no spaces),
// and the value must fit in T. Leading zeros are accepted.
template <class T>
std::optional<T> parse_decimal(std::string_view text) {
  static_assert(std::is_integral_v<T> && !std::is_same_v<T, bool>, "integer types only");
  if (text.empty()) return std::nullopt;
  T value = 0;
  for (char c : text) {
    if (c < '0' || c > '9') return std::nullopt;
    std::optional<T> times = safety::checked_mul<T>(value, T{10});
    std::optional<T> next = times ? safety::checked_add<T>(*times, static_cast<T>(c - '0')) : std::nullopt;
    if (!next) return std::nullopt;
    value = *next;
  }
  return value;
}

// The entries of a null-terminated argument vector, the terminating null
// included, so the result is never empty. Traps on a null argv.
inline safety::Span<char *> argv_span(char **argv) {
  if (argv == nullptr) safety::trap();
  // SAFETY: argv is an argument vector as main receives it (or one built the
  // same way): it ends with a null pointer. The loop stops at that entry, so
  // the span covers exactly the entries and the terminator.
  TUREEN_UNSAFE_BEGIN("count a null-terminated argument vector");
  std::size_t n = 0;
  while (argv[n] != nullptr) ++n;
  return safety::Span<char *>::from_raw(argv, n + 1);
  TUREEN_UNSAFE_END();
}

inline bool slot(const fs::path &name) { return name == ".tureen-slot-a" || name == ".tureen-slot-b"; }
inline fs::path root(const fs::path &app) { return slot(app.filename()) ? app.parent_path() : app; }

inline fs::path self_exe() {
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

class Lock {
 public:
#if defined(_WIN32)
  // A byte-range lock on a file in the installation directory. Who may
  // write there is decided by the directory's ACL.
  explicit Lock(const fs::path &base, bool wait = false) {
    h_ = CreateFileW((base / ".tureen-lock").c_str(), GENERIC_READ | GENERIC_WRITE,
                     FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS,
                     FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h_ == INVALID_HANDLE_VALUE) return;
    FILE_ATTRIBUTE_TAG_INFO tag{};
    OVERLAPPED ov{};
    if (!GetFileInformationByHandleEx(h_, FileAttributeTagInfo, &tag, sizeof tag) ||
        (tag.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
        !LockFileEx(h_, LOCKFILE_EXCLUSIVE_LOCK | (wait ? 0 : LOCKFILE_FAIL_IMMEDIATELY), 0, 1, 0, &ov)) {
      CloseHandle(h_);
      h_ = INVALID_HANDLE_VALUE;
    }
  }
  void release() {
    if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_);
    h_ = INVALID_HANDLE_VALUE;
  }
  bool held() const { return h_ != INVALID_HANDLE_VALUE; }
#else
  explicit Lock(const fs::path &base, bool wait = false) {
    fd_ = open(base.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    // A trial pointer in a shared writable directory is not an authorization
    // to execute another user's program.
    struct stat st{};
    if (fd_ >= 0 && (fstat(fd_, &st) != 0 || (st.st_uid != geteuid() && st.st_uid != 0) ||
                     (st.st_mode & (S_IWGRP | S_IWOTH)) || flock(fd_, LOCK_EX | (wait ? 0 : LOCK_NB)) != 0)) {
      close(fd_);
      fd_ = -1;
    }
  }
  void release() {
    if (fd_ >= 0) close(fd_);
    fd_ = -1;
  }
  bool held() const { return fd_ >= 0; }
#endif
  Lock(const Lock &) = delete;
  Lock &operator=(const Lock &) = delete;
  ~Lock() { release(); }

 private:
#if defined(_WIN32)
  HANDLE h_ = INVALID_HANDLE_VALUE;
#else
  int fd_ = -1;
#endif
};

// ---- pointers ----

inline fs::path pointer(const fs::path &base, const char *name) {
  std::error_code ec;
#if defined(_WIN32)
  const fs::path file = base / name;
  auto st = fs::symlink_status(file, ec);
  if (ec == std::errc::no_such_file_or_directory || st.type() == fs::file_type::not_found) return {};
  fs::path result;
  if (!ec && st.type() == fs::file_type::regular) {
    std::ifstream in(file, std::ios::binary);
    std::string text(32, '\0');
    in.read(text.data(), static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<size_t>(in.gcount()));
    result = text;
  }
#else
  fs::path result = fs::read_symlink(base / name, ec);
  if (ec == std::errc::no_such_file_or_directory) return {};
#endif
  if (ec || !slot(result) || !fs::is_directory(fs::symlink_status(base / result)))
    throw fs::filesystem_error("invalid update slot", base / name, std::make_error_code(std::errc::invalid_argument));
  return result;
}

inline bool has_pointer(const fs::path &base, const char *name) {
  std::error_code ec;
  return fs::symlink_status(base / name, ec).type() != fs::file_type::not_found && !ec;
}

// Creates or atomically replaces a pointer.
inline void set_pointer(const fs::path &base, const char *name, const fs::path &target) {
  const fs::path tmp = base / ".tureen-commit";
  std::error_code ec;
  fs::remove(tmp, ec);
#if defined(_WIN32)
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    out << target.string();
    out.close();
    if (!out) throw std::runtime_error("cannot write an update pointer");
  }
  if (!MoveFileExW(tmp.c_str(), (base / name).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    throw std::runtime_error("cannot replace an update pointer");
#else
  fs::create_symlink(target, tmp);
  fs::rename(tmp, base / name);
#endif
}

inline void clear_pointer(const fs::path &base, const char *name) { fs::remove(base / name); }

// ---- publishing ----

// The files of the running version that an update slot starts from. A
// package is flat: every non-hidden entry is a regular file. On macOS the
// app directory is X.app/Contents/MacOS and the bundle's Resources and
// Info.plist are part of it; the slot holds them flat, next to the
// executable (the runtime finds <name>.tpak there first).
inline std::vector<fs::path> package_files(const fs::path &app) {
  std::vector<fs::path> dirs{app}, files;
  const fs::path contents = app.parent_path();
  const bool bundle = app.filename() == "MacOS" && contents.filename() == "Contents";
  if (bundle) {
    std::error_code ec;
    if (fs::is_directory(contents / "Resources", ec)) dirs.push_back(contents / "Resources");
    if (fs::is_regular_file(fs::symlink_status(contents / "Info.plist", ec))) files.push_back(contents / "Info.plist");
  }
  for (const auto &dir : dirs)
    for (auto &item : fs::directory_iterator(dir)) {
      if (item.path().filename().string().front() == '.') continue;
#if defined(_WIN32)
      // WebView2's default user data folder (<exe>.WebView2) is state, not
      // part of the package; launch() points every slot at the base one.
      if (item.path().extension() == L".WebView2" && fs::is_directory(item.symlink_status())) continue;
#endif
      if (!fs::is_regular_file(item.symlink_status()))
        throw std::runtime_error("updates require a flat package of regular files");
      files.push_back(item.path());
    }
  std::set<fs::path> names;
  for (const auto &f : files)
    if (!names.insert(f.filename()).second) throw std::runtime_error("two package files have the same name");
  return files;
}

// Called under the installation lock after every download has been verified.
// A new file does not appear in the previous version, even after a crash.
inline void publish(const fs::path &app, const fs::path &staged, const std::string &id, const std::string &version) {
  const auto base = root(app);
  auto current = pointer(base, ".tureen-current");
  if ((!current.empty() ? base / current : base) != app || !pointer(base, ".tureen-trial").empty())
    throw std::runtime_error("restart before installing another update");
  const fs::path next = current == ".tureen-slot-a" ? ".tureen-slot-b" : ".tureen-slot-a";
  for (const auto &item : package_files(app)) {
    auto name = item.filename();
    if (fs::exists(staged / name)) {
#if !defined(_WIN32)
      fs::permissions(staged / name, fs::status(item).permissions() &
                                         (fs::perms::owner_all | fs::perms::group_all | fs::perms::others_all));
#endif
    } else {
      fs::copy_file(item, staged / name);
    }
  }
  {
    std::ofstream identity(staged / ".tureen-identity", std::ios::binary);
    identity << id << '\n' << version << '\n';
    identity.close();
    if (!identity) throw std::runtime_error("cannot save update identity");
  }
  fs::remove_all(base / next);
  fs::rename(staged, base / next);
  set_pointer(base, ".tureen-trial", next);
}

// ---- processes ----

#if defined(_WIN32)
struct Child {
  HANDLE process = nullptr, job = nullptr;
  explicit operator bool() const { return process != nullptr; }
};

inline int wait_for_exit(Child child) {
  if (!child) return 2;
  WaitForSingleObject(child.process, INFINITE);
  DWORD code = 2;
  GetExitCodeProcess(child.process, &code);
  CloseHandle(child.process);
  if (child.job) CloseHandle(child.job);
  return static_cast<int>(code);
}

// Quotes one argument for CommandLineToArgvW and the C runtime.
inline std::wstring quote_arg(const std::wstring &arg) {
  if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) return arg;
  std::wstring out = L"\"";
  for (size_t i = 0;; ++i) {
    size_t slashes = 0;
    while (i < arg.size() && arg[i] == L'\\') ++i, ++slashes;
    if (i == arg.size()) {
      out.append(slashes * 2, L'\\');
      break;
    }
    if (arg[i] == L'"') out.append(slashes * 2 + 1, L'\\');
    else out.append(slashes, L'\\');
    out.push_back(arg[i]);
  }
  return out + L"\"";
}

// A PROC_THREAD_ATTRIBUTE_LIST in memory from the process heap, which is
// aligned for any type. Deleted and freed on every path. get() is null if
// the list could not be made.
class AttributeList {
 public:
  explicit AttributeList(DWORD count) {
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, count, 0, &size);
    if (size == 0) return;
    list_ = static_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(HeapAlloc(GetProcessHeap(), 0, size));
    if (list_ && !InitializeProcThreadAttributeList(list_, count, 0, &size)) {
      HeapFree(GetProcessHeap(), 0, list_);
      list_ = nullptr;
    }
  }
  AttributeList(const AttributeList &) = delete;
  AttributeList &operator=(const AttributeList &) = delete;
  ~AttributeList() {
    if (!list_) return;
    DeleteProcThreadAttributeList(list_);
    HeapFree(GetProcessHeap(), 0, list_);
  }
  LPPROC_THREAD_ATTRIBUTE_LIST get() const { return list_; }

 private:
  LPPROC_THREAD_ATTRIBUTE_LIST list_ = nullptr;
};

// Starts exe with this process's arguments (after argv[0]), `extra` first.
// The child joins a job that kills it when this process goes away; it
// inherits only `handle` (may be null) and the standard handles.
inline Child spawn(const fs::path &exe, const std::vector<std::wstring> &extra, HANDLE handle) {
  std::wstring line = quote_arg(exe.wstring());
  for (const auto &a : extra) line += L" " + quote_arg(a);
  int n = 0;
  if (LPWSTR *args = CommandLineToArgvW(GetCommandLineW(), &n)) {
    // SAFETY: CommandLineToArgvW returns an array of n argument strings; a
    // negative n is treated as none.
    TUREEN_UNSAFE_BEGIN("argument array from CommandLineToArgvW");
    const auto list = safety::Span<LPWSTR>::from_raw(args, n > 0 ? static_cast<std::size_t>(n) : 0);
    TUREEN_UNSAFE_END();
    for (std::size_t i = 1; i < list.size(); ++i) line += L" " + quote_arg(safety::at(list, i));
    LocalFree(args);
  }
  std::vector<HANDLE> inherit;
  if (handle) inherit.push_back(handle);
  STARTUPINFOEXW si{};
  si.StartupInfo.cb = sizeof si;
  std::array<HANDLE, 3> std_handles{};
  const std::array<DWORD, 3> ids{STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
  bool all_std = true;
  for (std::size_t i = 0; i < ids.size(); ++i) {
    HANDLE h = GetStdHandle(ids[i]);
    if (!h || h == INVALID_HANDLE_VALUE ||
        !DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &std_handles[i], 0, TRUE,
                         DUPLICATE_SAME_ACCESS))
      all_std = false;
  }
  // A GUI launcher started from the shell has no standard handles.
  if (all_std) {
    inherit.insert(inherit.end(), std_handles.begin(), std_handles.end());
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = std_handles[0];
    si.StartupInfo.hStdOutput = std_handles[1];
    si.StartupInfo.hStdError = std_handles[2];
  }
  auto close_std = [&] {
    for (HANDLE h : std_handles)
      if (h) CloseHandle(h);
  };
  AttributeList attrs(1);
  si.lpAttributeList = attrs.get();
  if (!si.lpAttributeList) {
    close_std();
    return {};
  }
  std::optional<SIZE_T> list_bytes = safety::checked_mul<SIZE_T>(inherit.size(), sizeof(HANDLE));
  bool listed = inherit.empty() ||
                (list_bytes && UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                                         inherit.data(), *list_bytes, nullptr, nullptr));
  PROCESS_INFORMATION pi{};
  BOOL ok = listed && CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, !inherit.empty(),
                                     EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT,
                                     nullptr, nullptr, &si.StartupInfo, &pi);
  close_std();
  if (!ok) return {};
  Child child{pi.hProcess, CreateJobObjectW(nullptr, nullptr)};
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
  limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if (!child.job || !SetInformationJobObject(child.job, JobObjectExtendedLimitInformation, &limit, sizeof limit) ||
      !AssignProcessToJobObject(child.job, pi.hProcess)) {
    TerminateProcess(pi.hProcess, 2);
    CloseHandle(pi.hThread);
    wait_for_exit(child);
    return {};
  }
  AllowSetForegroundWindow(pi.dwProcessId);
  ResumeThread(pi.hThread);
  CloseHandle(pi.hThread);
  return child;
}

// Start the actual app once. Neither a successful preflight nor a clean
// exit commits a slot: only the window's initial-load callback writes the
// byte.
inline Child start_trial(const fs::path &exe, char **) {
  SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
  HANDLE rd = nullptr, wr = nullptr;
  if (!CreatePipe(&rd, &wr, &sa, 0)) return {};
  SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
  // Inheritable handles have 32 significant bits, also in 64-bit processes
  // (Microsoft: interprocess communication between 32-bit and 64-bit
  // applications), so the number survives the round trip.
  const std::string_view flag = kTrialFlag;
  Child child = spawn(exe, {std::wstring(flag.begin(), flag.end()), std::to_wstring(HandleToULong(wr))}, wr);
  CloseHandle(wr);
  bool ready = false;
  if (child) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(kTrialSeconds);
    for (;;) {
      DWORD avail = 0;
      if (!PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr)) break;  // closed: the trial exited
      if (avail) {
        char byte = 0;
        DWORD got = 0;
        ready = ReadFile(rd, &byte, 1, &got, nullptr) && got == 1 && byte == 'R';
        break;
      }
      if (std::chrono::steady_clock::now() >= deadline) break;
      WaitForSingleObject(child.process, 20);
    }
    if (!ready) {
      TerminateProcess(child.process, 2);
      wait_for_exit(child);
      child = {};
    }
  }
  CloseHandle(rd);
  return child;
}

// Runs the selected version and returns its exit status; -1 when it cannot
// be started. Windows has no exec: this process waits for it.
inline int run_selected(const fs::path &exe, char **) {
  Child child = spawn(exe, {}, nullptr);
  if (!child) {
    std::fprintf(stderr, "tureen: cannot start the selected update (error %lu); using base package\n",
                 GetLastError());
    return -1;
  }
  return wait_for_exit(child);
}

// ---- the trial's side ----

struct Ready {
  HANDLE h = nullptr;
};

inline bool parse_ready(const char *arg, Ready &out) {
  std::optional<ULONG> value = arg ? parse_decimal<ULONG>(arg) : std::nullopt;
  if (!value || !*value) return false;
  HANDLE h = ULongToHandle(*value);
  if (GetFileType(h) != FILE_TYPE_PIPE || !SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0)) return false;
  out.h = h;
  return true;
}

inline bool signal_ready(Ready &r) {
  DWORD written = 0;
  bool ok = r.h && WriteFile(r.h, "R", 1, &written, nullptr) && written == 1;
  if (r.h) CloseHandle(r.h);
  r.h = nullptr;
  return ok;
}
#else
using Child = pid_t;

// Owns one file descriptor and closes it on every path.
class UniqueFd {
 public:
  explicit UniqueFd(int fd = -1) noexcept : fd_(fd) {}
  UniqueFd(UniqueFd &&o) noexcept : fd_(std::exchange(o.fd_, -1)) {}
  UniqueFd &operator=(UniqueFd &&o) noexcept {
    if (this != &o) {
      reset();
      fd_ = std::exchange(o.fd_, -1);
    }
    return *this;
  }
  UniqueFd(const UniqueFd &) = delete;
  UniqueFd &operator=(const UniqueFd &) = delete;
  ~UniqueFd() { reset(); }
  int get() const noexcept { return fd_; }
  void reset() noexcept {
    if (fd_ >= 0) close(fd_);
    fd_ = -1;
  }

 private:
  int fd_;
};

inline int wait_for_exit(pid_t child) {
  int status = 0;
  if (child <= 0) return 2;
  while (waitpid(child, &status, 0) < 0)
    if (errno != EINTR) return 2;
  return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

// Start the actual app once. Neither a successful preflight nor exit(0)
// commits a slot: only the window's initial-load callback writes this byte.
inline pid_t start_trial(const fs::path &exe, char **argv) {
  std::array<int, 2> pipefd{-1, -1};
#if defined(__linux__)
  if (pipe2(pipefd.data(), O_CLOEXEC) != 0) return -1;
#else
  if (pipe(pipefd.data()) != 0) return -1;
  for (int fd : pipefd) fcntl(fd, F_SETFD, FD_CLOEXEC);
#endif
  UniqueFd reader(pipefd[0]), writer(pipefd[1]);
  // GUI launchers need not provide stdio. Never mistake stdout/stderr
  // from the app for a readiness notification.
  if (writer.get() <= STDERR_FILENO) {
    UniqueFd moved(fcntl(writer.get(), F_DUPFD_CLOEXEC, STDERR_FILENO + 1));
    if (moved.get() < 0) return -1;
    writer = std::move(moved);
  }
  std::string flag(kTrialFlag), fd_arg = std::to_string(writer.get());
  const safety::Span<char *> given = argv_span(argv);
  std::vector<char *> args{safety::at(given, 0), flag.data(), fd_arg.data()};
  // given ends with the terminating null, which is added below.
  for (std::size_t i = 1; i + 1 < given.size(); ++i) args.push_back(safety::at(given, i));
  args.push_back(nullptr);
  const pid_t parent = getpid(), child = fork();
  if (child == 0) {
    // The child execs or exits; no destructor runs here.
    close(reader.get());
#if defined(__linux__)
    if (prctl(PR_SET_PDEATHSIG, SIGKILL)) _exit(2);
#endif
    if (getppid() != parent || fcntl(writer.get(), F_SETFD, 0) < 0) _exit(2);
    execv(exe.c_str(), args.data());
    _exit(2);
  }
  writer.reset();
  bool ready = false;
  if (child > 0) {
    using namespace std::chrono;
    const auto deadline = steady_clock::now() + seconds(kTrialSeconds);
    pollfd fd{reader.get(), POLLIN, 0};
    for (;;) {
      auto ms = duration_cast<milliseconds>(deadline - steady_clock::now()).count();
      if (ms <= 0) break;
      if (poll(&fd, 1, static_cast<int>(ms)) < 0 && errno == EINTR) continue;
      char byte;
      ready = (fd.revents & POLLIN) && read(fd.fd, &byte, 1) == 1 && byte == 'R';
      break;
    }
    if (!ready) {
      kill(child, SIGKILL);
      wait_for_exit(child);
    }
  }
  return ready ? child : -1;
}

inline int run_selected(const fs::path &exe, char **argv) {
  execv(exe.c_str(), argv);
  std::perror("tureen: cannot execute selected update; using base package");
  return -1;
}

// ---- the trial's side ----

struct Ready {
  int fd = -1;
};

#if defined(__APPLE__)
inline std::atomic<bool> &ready_sent() {
  static std::atomic<bool> sent{false};
  return sent;
}
#endif

inline bool parse_ready(const char *arg, Ready &out) {
  std::optional<int> parsed = arg ? parse_decimal<int>(arg) : std::nullopt;
  if (!parsed) return false;
  const int fd = *parsed;
  struct stat st{};
  if (fd <= STDERR_FILENO || fstat(fd, &st) != 0 || !S_ISFIFO(st.st_mode) ||
      (fcntl(fd, F_GETFL) & O_ACCMODE) != O_WRONLY || fcntl(fd, F_SETFD, FD_CLOEXEC) < 0)
    return false;
#if defined(__APPLE__)
  // No parent-death signal on macOS: until the trial is ready, leave when
  // the launcher goes away (it no longer counts on this process).
  const pid_t parent = getppid();
  UniqueFd kq(kqueue());
  struct kevent ev;
  EV_SET(&ev, parent, EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, nullptr);
  if (parent <= 1 || kq.get() < 0 || kevent(kq.get(), &ev, 1, nullptr, 0, nullptr) != 0) return false;
  // The thread owns the queue and holds nothing else. It is detached because
  // it waits for the launcher's exit, which may never come; at that point it
  // ends the process unless the trial is ready.
  std::thread([kq = std::move(kq)] {
    struct kevent got;
    while (kevent(kq.get(), nullptr, 0, &got, 1, nullptr) < 0 && errno == EINTR) {
    }
    if (!ready_sent()) _exit(2);
  }).detach();
#endif
  out.fd = fd;
  return true;
}

inline bool signal_ready(Ready &r) {
#if defined(__APPLE__)
  ready_sent() = true;
#endif
  bool ok = r.fd >= 0 && write(r.fd, "R", 1) == 1;
  if (r.fd >= 0) close(r.fd);
  r.fd = -1;
  return ok;
}
#endif

// Consumes `--tureen-trial-start <n>` when this executable runs from a slot.
// Returns 0 (not a trial), 1 (a trial; argc and argv no longer hold the two
// arguments) or -1 (invalid: exit).
// An argv whose length does not match argc is invalid.
inline int take_trial_args(const fs::path &exe, int &argc, char **argv, Ready &out) {
  if (argc < 3 || !slot(exe.parent_path().filename())) return 0;
  const safety::Span<char *> args = argv_span(argv);
  if (args.size() != static_cast<std::size_t>(argc) + 1) return -1;
  if (std::string_view(safety::at(args, 1)) != kTrialFlag) return 0;
  if (!parse_ready(safety::at(args, 2), out)) return -1;
  // Moves the remaining arguments and the terminating null down by two.
  for (std::size_t i = 1; i + 2 < args.size(); ++i) safety::at(args, i) = safety::at(args, i + 2);
  argc -= 2;
  return 1;
}

// -1 means continue in the base executable. Consume the trial before
// launching it so supervisor death before readiness keeps the previous slot.
inline int launch(const fs::path &exe, char **argv, bool try_update = true) {
  auto base = exe.parent_path();
  if (slot(base.filename())) return -1;
  // While the first trial is starting both pointers can be absent. Its
  // slot directory is still present; a second launcher must take the lock.
  if (!fs::exists(base / ".tureen-slot-a") && !has_pointer(base, ".tureen-current") &&
      !has_pointer(base, ".tureen-trial"))
    return -1;
  Lock lock(base, true);
  if (!lock.held()) throw std::runtime_error("cannot lock update slots");
  auto current = pointer(base, ".tureen-current"), trial = pointer(base, ".tureen-trial");
#if defined(_WIN32)
  // A slot keeps the WebView2 data (storage, cookies) of the base package.
  if (!GetEnvironmentVariableW(L"WEBVIEW2_USER_DATA_FOLDER", nullptr, 0))
    SetEnvironmentVariableW(L"WEBVIEW2_USER_DATA_FOLDER", (base / (exe.filename().wstring() + L".WebView2")).c_str());
#endif
  if (try_update && !trial.empty()) {
    clear_pointer(base, ".tureen-trial");
    Child child = start_trial(base / trial / exe.filename(), argv);
#if defined(_WIN32)
    if (child) {
#else
    if (child > 0) {
#endif
      set_pointer(base, ".tureen-current", trial);
      lock.release();
      return wait_for_exit(child);
    }
    std::fprintf(stderr, "tureen: update health check failed; starting the previous version\n");
  }
  if (!current.empty()) {
    lock.release();
    return run_selected(base / current / exe.filename(), argv);
  }
  return -1;
}
}  // namespace tureen::update
