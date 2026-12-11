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

#include <cerrno>
#include <chrono>
#include <charconv>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace tureen::update {
namespace fs = std::filesystem;
constexpr int kHealthy = 78;
inline constexpr char kTrialFlag[] = "--tureen-trial-start";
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

// Starts exe with this process's arguments (after argv[0]), `extra` first.
// The child joins a job that kills it when this process goes away; it
// inherits only `handle` (may be null) and the standard handles.
inline Child spawn(const fs::path &exe, const std::vector<std::wstring> &extra, HANDLE handle) {
  std::wstring line = quote_arg(exe.wstring());
  for (const auto &a : extra) line += L" " + quote_arg(a);
  int n = 0;
  if (LPWSTR *args = CommandLineToArgvW(GetCommandLineW(), &n)) {
    for (int i = 1; i < n; ++i) line += L" " + quote_arg(args[i]);
    LocalFree(args);
  }
  std::vector<HANDLE> inherit;
  if (handle) inherit.push_back(handle);
  STARTUPINFOEXW si{};
  si.StartupInfo.cb = sizeof si;
  HANDLE std_handles[3]{};
  const DWORD ids[3]{STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
  bool all_std = true;
  for (int i = 0; i < 3; ++i) {
    HANDLE h = GetStdHandle(ids[i]);
    if (!h || h == INVALID_HANDLE_VALUE ||
        !DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &std_handles[i], 0, TRUE,
                         DUPLICATE_SAME_ACCESS))
      all_std = false;
  }
  // A GUI launcher started from the shell has no standard handles.
  if (all_std) {
    inherit.insert(inherit.end(), std_handles, std_handles + 3);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = std_handles[0];
    si.StartupInfo.hStdOutput = std_handles[1];
    si.StartupInfo.hStdError = std_handles[2];
  }
  auto close_std = [&] {
    for (HANDLE h : std_handles)
      if (h) CloseHandle(h);
  };
  SIZE_T size = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
  std::vector<char> attrs(size);
  si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrs.data());
  if (!InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size)) {
    close_std();
    return {};
  }
  bool listed = inherit.empty() ||
                UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit.data(),
                                          inherit.size() * sizeof(HANDLE), nullptr, nullptr);
  PROCESS_INFORMATION pi{};
  BOOL ok = listed && CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, !inherit.empty(),
                                     EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT,
                                     nullptr, nullptr, &si.StartupInfo, &pi);
  DeleteProcThreadAttributeList(si.lpAttributeList);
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
  Child child = spawn(exe, {std::wstring(kTrialFlag, kTrialFlag + sizeof kTrialFlag - 1),
                            std::to_wstring(reinterpret_cast<uintptr_t>(wr))},
                      wr);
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
  uintptr_t value = 0;
  auto end = arg + std::strlen(arg);
  auto r = std::from_chars(arg, end, value);
  if (r.ec != std::errc{} || r.ptr != end || !value) return false;
  HANDLE h = reinterpret_cast<HANDLE>(value);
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

inline int wait_for_exit(pid_t child) {
  int status;
  if (child <= 0) return 2;
  while (waitpid(child, &status, 0) < 0)
    if (errno != EINTR) return 2;
  return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

// Start the actual app once. Neither a successful preflight nor exit(0)
// commits a slot: only the window's initial-load callback writes this byte.
inline pid_t start_trial(const fs::path &exe, char **argv) {
  int pipefd[2];
#if defined(__linux__)
  if (pipe2(pipefd, O_CLOEXEC) != 0) return -1;
#else
  if (pipe(pipefd) != 0) return -1;
  for (int fd : pipefd) fcntl(fd, F_SETFD, FD_CLOEXEC);
#endif
  // GUI launchers need not provide stdio. Never mistake stdout/stderr
  // from the app for a readiness notification.
  if (pipefd[1] <= STDERR_FILENO) {
    int writer = fcntl(pipefd[1], F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
    close(pipefd[1]);
    if (writer < 0) {
      close(pipefd[0]);
      return -1;
    }
    pipefd[1] = writer;
  }
  std::string flag(kTrialFlag), fd_arg = std::to_string(pipefd[1]);
  std::vector<char *> args{argv[0], flag.data(), fd_arg.data()};
  for (auto p = argv + 1; *p; ++p) args.push_back(*p);
  args.push_back(nullptr);
  const pid_t parent = getpid(), child = fork();
  if (child == 0) {
    close(pipefd[0]);
#if defined(__linux__)
    if (prctl(PR_SET_PDEATHSIG, SIGKILL)) _exit(2);
#endif
    if (getppid() != parent || fcntl(pipefd[1], F_SETFD, 0) < 0) _exit(2);
    execv(exe.c_str(), args.data());
    _exit(2);
  }
  close(pipefd[1]);
  bool ready = false;
  if (child > 0) {
    using namespace std::chrono;
    const auto deadline = steady_clock::now() + seconds(kTrialSeconds);
    pollfd fd{pipefd[0], POLLIN, 0};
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
  close(pipefd[0]);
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
  int fd = -1;
  auto end = arg + std::strlen(arg);
  auto r = std::from_chars(arg, end, fd);
  struct stat st{};
  if (r.ec != std::errc{} || r.ptr != end || fd <= STDERR_FILENO || fstat(fd, &st) != 0 || !S_ISFIFO(st.st_mode) ||
      (fcntl(fd, F_GETFL) & O_ACCMODE) != O_WRONLY || fcntl(fd, F_SETFD, FD_CLOEXEC) < 0)
    return false;
#if defined(__APPLE__)
  // No parent-death signal on macOS: until the trial is ready, leave when
  // the launcher goes away (it no longer counts on this process).
  const pid_t parent = getppid();
  int kq = kqueue();
  struct kevent ev;
  EV_SET(&ev, parent, EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, nullptr);
  if (parent <= 1 || kq < 0 || kevent(kq, &ev, 1, nullptr, 0, nullptr) != 0) return false;
  std::thread([kq] {
    struct kevent got;
    while (kevent(kq, nullptr, 0, &got, 1, nullptr) < 0 && errno == EINTR) {
    }
    if (!ready_sent()) _exit(2);
    close(kq);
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
inline int take_trial_args(const fs::path &exe, int &argc, char **argv, Ready &out) {
  if (argc < 3 || !slot(exe.parent_path().filename()) || std::strcmp(argv[1], kTrialFlag) != 0) return 0;
  if (!parse_ready(argv[2], out)) return -1;
  for (int i = 1; i < argc - 1; ++i) argv[i] = argv[i + 2];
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
