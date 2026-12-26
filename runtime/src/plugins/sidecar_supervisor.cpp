#include "sidecar_supervisor.h"
#include "../safety/checked.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <vector>
#if !defined(_WIN32)
#include <pthread.h>
#endif

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <wchar.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

#ifdef TUREEN_PLUGIN_BLAKE3
#include "blake3.h"
#endif

#include "manifest.h"
#include "ops.h"
#include "sidecar_protocol.h"

namespace tureen::sidecar {

namespace {

using Clock = std::chrono::steady_clock;
using json::Value;

constexpr const char *kErrProtocol = "E_PROTOCOL";
constexpr const char *kErrPluginCrashed = "E_PLUGIN_CRASHED";

bool valid_error_code(const std::string &code) {
  static const std::set<std::string> kCodes = {
      "E_PERMISSION_DENIED", "E_INVALID_ARGUMENT", "E_NOT_FOUND", "E_ALREADY_EXISTS", "E_UNSUPPORTED",
      "E_CANCELLED", "E_TIMEOUT", "E_LIMIT", "E_IO", "E_NETWORK", "E_BUSY", "E_SIGNATURE", "E_INTERNAL"};
  return kCodes.count(code) != 0;
}

bool only_keys(const Value &v, std::initializer_list<const char *> keys, std::string &error) {
  for (const auto &f : v.fields()) {
    bool ok = false;
    for (const char *k : keys) ok = ok || f.first == k;
    if (!ok) {
      error = "unknown key \"" + f.first + "\"";
      return false;
    }
  }
  return true;
}

bool get_u64(const Value &v, const char *key, uint64_t &out) {
  const Value *x = v.get(key);
  if (!x || !x->is_number()) return false;
  auto n = x->as_int();
  if (!n || *n < 0) return false;
  out = static_cast<uint64_t>(*n);
  return true;
}

#ifdef TUREEN_PLUGIN_BLAKE3
std::string hex_of(const std::array<unsigned char, BLAKE3_OUT_LEN> &data) {
  static constexpr std::string_view k = "0123456789abcdef";
  std::string out;
  out.reserve(data.size() * 2);
  for (auto byte : data) {
    out.push_back(k[byte >> 4]);
    out.push_back(k[byte & 15]);
  }
  return out;
}
#endif

bool verify_binary_file(const std::string &path, uint64_t expected_size, const std::string &expected_hash,
                        std::string &error) {
#if defined(TUREEN_PLUGIN_BLAKE3)
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    error = "cannot open sidecar binary";
    return false;
  }
  blake3_hasher h;
  blake3_hasher_init(&h);
  uint64_t total = 0;
  std::array<char, 65536> buf;
  while (f) {
    f.read(buf.data(), buf.size());
    std::streamsize n = f.gcount();
    if (n <= 0) break;
    total += static_cast<uint64_t>(n);
    if (total > expected_size) break;
    blake3_hasher_update(&h, buf.data(), static_cast<size_t>(n));
  }
  if (!f.eof() || total != expected_size) {
    error = "sidecar binary size differs from the locked manifest";
    return false;
  }
  std::array<unsigned char, BLAKE3_OUT_LEN> out;
  blake3_hasher_finalize(&h, out.data(), out.size());
  if (hex_of(out) != expected_hash) {
    error = "sidecar binary BLAKE3 differs from the locked manifest";
    return false;
  }
  return true;
#else
  (void)path;
  (void)expected_size;
  (void)expected_hash;
  error = "BLAKE3 support was not built into this runtime";
  return false;
#endif
}

#if defined(_WIN32)
using PipeHandle = HANDLE;
[[maybe_unused]] inline bool pipe_valid(PipeHandle h) { return h != nullptr && h != INVALID_HANDLE_VALUE; }
inline void pipe_close(PipeHandle &h) {
  if (pipe_valid(h)) CloseHandle(h);
  h = INVALID_HANDLE_VALUE;
}
#else
using PipeHandle = int;
[[maybe_unused]] inline bool pipe_valid(PipeHandle h) { return h >= 0; }
inline void pipe_close(PipeHandle &h) {
  if (h >= 0) ::close(h);
  h = -1;
}
#endif

struct ProcessIo {
  PipeHandle to_child{};
  PipeHandle from_child{};
  PipeHandle err_child{};
#if defined(_WIN32)
  HANDLE process = nullptr;
  HANDLE job = nullptr;
  DWORD pid = 0;
  ProcessIo() : to_child(INVALID_HANDLE_VALUE), from_child(INVALID_HANDLE_VALUE), err_child(INVALID_HANDLE_VALUE) {}
#else
  pid_t pid = 0;
  ProcessIo() : to_child(-1), from_child(-1), err_child(-1) {}
#endif
  bool writer_stop = false;
  bool stopped = false;
  bool failed = false;
  int exit_status = -1;
  std::deque<std::string> control_q;
  std::deque<std::string> binary_q;
  size_t control_bytes = 0;
  size_t binary_bytes = 0;
  ~ProcessIo() {
    pipe_close(to_child);
    pipe_close(from_child);
    pipe_close(err_child);
#if defined(_WIN32)
    if (job) CloseHandle(job);
    if (process) CloseHandle(process);
#endif
  }
};

int read_some(PipeHandle fd, char *buf, size_t n, int timeout_ms) {
#if defined(_WIN32)
  auto deadline = timeout_ms >= 0 ? std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms)
                                  : std::chrono::steady_clock::time_point::max();
  for (;;) {
    DWORD avail = 0;
    if (PeekNamedPipe(fd, nullptr, 0, nullptr, &avail, nullptr)) {
      if (avail > 0) {
        DWORD want = static_cast<DWORD>(n < avail ? n : avail);
        DWORD got = 0;
        if (!ReadFile(fd, buf, want, &got, nullptr)) return -1;
        return got == 0 ? 0 : static_cast<int>(got);
      }
    } else {
      DWORD e = GetLastError();
      if (e == ERROR_BROKEN_PIPE || e == ERROR_PIPE_NOT_CONNECTED) return 0;
      if (e != ERROR_NO_DATA) return -1;
    }
    if (timeout_ms == 0) return -3;
    if (timeout_ms > 0 && std::chrono::steady_clock::now() >= deadline) return -3;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
#else
  if (timeout_ms >= 0) {
    pollfd p{fd, POLLIN, 0};
    int pr = ::poll(&p, 1, timeout_ms);
    if (pr == 0) return -3;
    if (pr < 0) return errno == EINTR ? -3 : -1;
  }
  for (;;) {
    ssize_t r = ::read(fd, buf, n);
    if (r < 0) {
      if (errno == EINTR) continue;
      if (errno == EAGAIN) return -3;
      return -1;
    }
    return static_cast<int>(r);
  }
#endif
}

int read_exact(PipeHandle fd, safety::Span<char> buf, int timeout_ms, const std::atomic<bool> *stop) {
  size_t got = 0;
  auto deadline = timeout_ms >= 0 ? std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms)
                                  : std::chrono::steady_clock::time_point::max();
  while (got < buf.size()) {
    if (stop && stop->load()) return -2;
    int wait_ms = -1;
    if (timeout_ms >= 0) {
      auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
      if (left <= 0) return -3;
      wait_ms = static_cast<int>(left > 200 ? 200 : left);
    }
    auto tail = safety::subspan(buf, got, buf.size() - got);
    int r = read_some(fd, tail.data(), tail.size(), wait_ms);
    if (r == -3) {
      if (timeout_ms >= 0 && std::chrono::steady_clock::now() >= deadline) return -3;
      continue;
    }
    if (r < 0) return -1;
    if (r == 0) return 0;
    got += static_cast<size_t>(r);
  }
  return 1;
}

bool write_all(PipeHandle fd, std::string_view data) {
  size_t off = 0;
  while (off < data.size()) {
    auto tail = data.substr(off);
#if defined(_WIN32)
    DWORD wrote = 0;
    if (!WriteFile(fd, tail.data(), static_cast<DWORD>(tail.size()), &wrote, nullptr)) return false;
    if (wrote == 0) return false;
    off += wrote;
#else
    ssize_t n = ::write(fd, tail.data(), tail.size());
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    if (n == 0) return false;
    off += static_cast<size_t>(n);
#endif
  }
  return true;
}

void terminate_sidecar(ProcessIo &pio, bool force) {
#if defined(_WIN32)
  if (pio.job) TerminateJobObject(pio.job, force ? 137u : 143u);
  else if (pio.process) TerminateProcess(pio.process, force ? 137u : 143u);
#else
  if (pio.pid > 0) ::kill(-pio.pid, force ? SIGKILL : SIGTERM);
#endif
}

void reap_sidecar(ProcessIo &pio) {
#if defined(_WIN32)
  if (pio.process) {
    if (WaitForSingleObject(pio.process, 0) == WAIT_TIMEOUT) {
      terminate_sidecar(pio, true);
      WaitForSingleObject(pio.process, 5000);
    }
    DWORD code = 0;
    if (GetExitCodeProcess(pio.process, &code)) pio.exit_status = static_cast<int>(code);
    CloseHandle(pio.process);
    pio.process = nullptr;
  }
  if (pio.job) {
    CloseHandle(pio.job);
    pio.job = nullptr;
  }
  pio.pid = 0;
#else
  if (pio.pid > 0) {
    int st = 0;
    pid_t r = ::waitpid(pio.pid, &st, WNOHANG);
    if (r == 0) {
      ::kill(-pio.pid, SIGKILL);
      ::waitpid(pio.pid, &st, 0);
    }
    pio.exit_status = st;
    pio.pid = 0;
  }
#endif
}

#if defined(_WIN32)
bool spawn_sidecar(const SupervisorConfig &cfg, ProcessIo &pio, std::string &error) {
  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof sa;
  sa.bInheritHandle = TRUE;
  HANDLE in_r = nullptr, in_w = nullptr, out_r = nullptr, out_w = nullptr, err_r = nullptr, err_w = nullptr;
  if (!CreatePipe(&in_r, &in_w, &sa, 0) || !CreatePipe(&out_r, &out_w, &sa, 0) ||
      !CreatePipe(&err_r, &err_w, &sa, 0)) {
    error = "cannot create sidecar pipes";
    if (in_r) CloseHandle(in_r);
    if (in_w) CloseHandle(in_w);
    if (out_r) CloseHandle(out_r);
    if (out_w) CloseHandle(out_w);
    if (err_r) CloseHandle(err_r);
    if (err_w) CloseHandle(err_w);
    return false;
  }
  SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);
  auto to_wide = [](const std::string &s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
  };
  auto env_w = [](const wchar_t *name) -> std::wstring {
    DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
    if (!n) return {};
    std::wstring v(n, L'\0');
    DWORD got = GetEnvironmentVariableW(name, v.data(), n);
    v.resize(got);
    return v;
  };
  auto quote = [](const std::wstring &arg) {
    std::wstring out = L"\"";
    size_t backslashes = 0;
    for (wchar_t c : arg) {
      if (c == L'\\') {
        backslashes++;
      } else if (c == L'"') {
        out.append(backslashes * 2 + 1, L'\\');
        out.push_back(L'"');
        backslashes = 0;
      } else {
        out.append(backslashes, L'\\');
        backslashes = 0;
        out.push_back(c);
      }
    }
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
  };
  std::wstring cmd = quote(to_wide(cfg.binary_path));
  std::vector<std::wstring> env;
  std::wstring sysroot = env_w(L"SystemRoot");
  if (!sysroot.empty()) env.push_back(L"SystemRoot=" + sysroot);
  std::wstring temp = env_w(L"TEMP");
  if (temp.empty()) temp = env_w(L"TMP");
  if (!temp.empty()) env.push_back(L"TEMP=" + temp);
  if (!env_w(L"TMP").empty()) env.push_back(L"TMP=" + env_w(L"TMP"));
  for (const wchar_t *k : {L"HOME", L"LANG", L"LC_ALL"}) {
    auto v = env_w(k);
    if (!v.empty()) env.push_back(std::wstring(k) + L"=" + v);
  }
  env.push_back(L"TUREEN_SIDECAR_PROTOCOL=1");
  std::sort(env.begin(), env.end(), [](const std::wstring &a, const std::wstring &b) {
    return _wcsicmp(a.c_str(), b.c_str()) < 0;
  });
  std::wstring env_block;
  for (const auto &e : env) {
    env_block += e;
    env_block.push_back(L'\0');
  }
  env_block.push_back(L'\0');
  STARTUPINFOEXW si{};
  si.StartupInfo.cb = sizeof si;
  si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  si.StartupInfo.hStdInput = in_r;
  si.StartupInfo.hStdOutput = out_w;
  si.StartupInfo.hStdError = err_w;
  SIZE_T attr_size = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
  std::vector<char> attr_buf(attr_size);
  auto attr = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buf.data());
  bool attr_ok = attr_size > 0 && InitializeProcThreadAttributeList(attr, 1, 0, &attr_size);
  HANDLE inherit[3] = {in_r, out_w, err_w};
  if (attr_ok)
    attr_ok = UpdateProcThreadAttribute(attr, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof inherit, nullptr,
                                        nullptr) != 0;
  PROCESS_INFORMATION pi{};
  std::vector<wchar_t> cmdline(cmd.begin(), cmd.end());
  cmdline.push_back(L'\0');
  BOOL ok = attr_ok && CreateProcessW(to_wide(cfg.binary_path).c_str(), cmdline.data(), nullptr, nullptr, TRUE,
                                      CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
                                      env_block.data(), nullptr, &si.StartupInfo, &pi);
  if (attr_ok) DeleteProcThreadAttributeList(attr);
  CloseHandle(in_r);
  CloseHandle(out_w);
  CloseHandle(err_w);
  if (!ok) {
    error = "cannot spawn sidecar process (error " + std::to_string(GetLastError()) + ")";
    CloseHandle(in_w);
    CloseHandle(out_r);
    CloseHandle(err_r);
    return false;
  }
  CloseHandle(pi.hThread);
  HANDLE job = CreateJobObjectW(nullptr, nullptr);
  if (job) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
    limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limit, sizeof limit) ||
        !AssignProcessToJobObject(job, pi.hProcess)) {
      CloseHandle(job);
      job = nullptr;
    }
  }
  pio.to_child = in_w;
  pio.from_child = out_r;
  pio.err_child = err_r;
  pio.process = pi.hProcess;
  pio.job = job;
  pio.pid = pi.dwProcessId;
  return true;
}
#elif defined(__ANDROID__)
// Android has no sidecar packaging contract. Never launch desktop binaries.
bool spawn_sidecar(const SupervisorConfig &, ProcessIo &, std::string &error) {
  error = "sidecar plugins are not supported on Android";
  return false;
}
#else
using PipePair = std::array<int, 2>;
bool make_spawn_pipe(PipePair &fds) {
#if defined(__linux__)
  if (::pipe2(fds.data(), O_CLOEXEC) == 0) return true;
  return false;
#else
  if (::pipe(fds.data()) != 0) return false;
  ::fcntl(fds[0], F_SETFD, FD_CLOEXEC);
  ::fcntl(fds[1], F_SETFD, FD_CLOEXEC);
  return true;
#endif
}

bool spawn_sidecar(const SupervisorConfig &cfg, ProcessIo &pio, std::string &error) {
  PipePair in{-1, -1}, out{-1, -1}, err{-1, -1};
  auto close_pipes = [&] {
    for (const auto &pair : {in, out, err})
      for (int fd : pair)
        if (fd >= 0) ::close(fd);
  };
  if (!make_spawn_pipe(in) || !make_spawn_pipe(out) || !make_spawn_pipe(err)) {
    close_pipes();
    error = "cannot create sidecar pipes";
    return false;
  }
  // Build argv/env before spawn: posix_spawn runs no C++ code in the child.
  std::string exe = cfg.binary_path;
  std::vector<char *> argv{exe.data(), nullptr};
  std::vector<std::string> env_storage;
  for (const char *k : {"HOME", "TMPDIR", "LANG", "LC_ALL"}) {
    const char *v = std::getenv(k);
    if (v && *v) env_storage.push_back(std::string(k) + "=" + v);
  }
  env_storage.push_back("TUREEN_SIDECAR_PROTOCOL=1");
  std::vector<char *> envp;
  for (auto &e : env_storage) envp.push_back(e.data());
  envp.push_back(nullptr);

  posix_spawn_file_actions_t fa;
  if (::posix_spawn_file_actions_init(&fa) != 0) {
    close_pipes();
    error = "cannot initialise sidecar spawn actions";
    return false;
  }
  auto dup_child = [&](int from, int to) {
    if (from != to) {
      ::posix_spawn_file_actions_adddup2(&fa, from, to);
      ::posix_spawn_file_actions_addclose(&fa, from);
    }
  };
  dup_child(in[0], STDIN_FILENO);
  dup_child(out[1], STDOUT_FILENO);
  dup_child(err[1], STDERR_FILENO);
  // Close unrelated inherited descriptors in the child. Keep the pipe ends
  // just until their dup2/close actions have run.
  std::set<int> skip = {0, 1, 2, in[0], in[1], out[0], out[1], err[0], err[1]};
  std::vector<int> open_fds;
#if defined(__linux__)
  if (DIR *d = ::opendir("/proc/self/fd")) {
    int self_fd = ::dirfd(d);
    while (dirent *e = ::readdir(d)) {
      int fd = std::atoi(std::data(e->d_name));
      if (fd > 2 && fd != self_fd) open_fds.push_back(fd);
    }
    ::closedir(d);
  }
#else
  long lim = ::sysconf(_SC_OPEN_MAX);
  if (lim <= 0 || lim > 65536) lim = 65536;
  for (int fd = 3; fd < lim; fd++)
    if (::fcntl(fd, F_GETFD) != -1) open_fds.push_back(fd);
#endif
  for (int fd : open_fds)
    if (!skip.count(fd)) ::posix_spawn_file_actions_addclose(&fa, fd);
  for (int fd : {in[1], out[0], err[0]}) ::posix_spawn_file_actions_addclose(&fa, fd);

  posix_spawnattr_t attr;
  if (::posix_spawnattr_init(&attr) != 0) {
    ::posix_spawn_file_actions_destroy(&fa);
    close_pipes();
    error = "cannot initialise sidecar spawn attributes";
    return false;
  }
  sigset_t empty;
  sigemptyset(&empty);
  ::posix_spawnattr_setsigmask(&attr, &empty);
#ifdef POSIX_SPAWN_SETSID
  // setsid makes the child a new session and process-group leader; setting
  // POSIX_SPAWN_SETPGROUP as well fails with EPERM in glibc.
  short flags = POSIX_SPAWN_SETSID | POSIX_SPAWN_SETSIGMASK;
#else
  ::posix_spawnattr_setpgroup(&attr, 0);
  short flags = POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK;
#endif
  ::posix_spawnattr_setflags(&attr, flags);
  pid_t pid = 0;
  int rc = ::posix_spawn(&pid, exe.c_str(), &fa, &attr, argv.data(), envp.data());
  ::posix_spawnattr_destroy(&attr);
  ::posix_spawn_file_actions_destroy(&fa);
  ::close(in[0]);
  ::close(out[1]);
  ::close(err[1]);
  if (rc != 0) {
    ::close(in[1]);
    ::close(out[0]);
    ::close(err[0]);
    error = std::string("cannot spawn sidecar process: ") + std::strerror(rc);
    return false;
  }
  // Parent ends are CLOEXEC; keep them non-inheritable across other spawns.
  ::fcntl(in[1], F_SETFD, FD_CLOEXEC);
  ::fcntl(out[0], F_SETFD, FD_CLOEXEC);
  ::fcntl(err[0], F_SETFD, FD_CLOEXEC);
  pio.to_child = in[1];
  pio.from_child = out[0];
  pio.err_child = err[0];
  pio.pid = pid;
  return true;
}
#endif

}  // namespace

struct Supervisor::Impl : std::enable_shared_from_this<Supervisor::Impl> {
  enum class State { Stopped, Starting, Ready, Backoff, Quarantined, Stopping };

  SupervisorConfig cfg;
  Callbacks cb;
  mutable std::mutex mu;
  std::condition_variable cv;
  State state = State::Stopped;
  uint64_t generation = 0;
  std::shared_ptr<ProcessIo> io;
  int threads = 0;
  bool shutting_down = false;

  std::set<std::string> expected_ops;
  uint64_t next_call = 1;
  uint64_t next_sidecar_call = 1;
  uint64_t highest_sidecar_call = 0;
  uint32_t next_stream = 1;
  uint64_t active_streams = 0;

  struct Stream {
    uint32_t id = 0;
    std::string port;
    bool input = false;
    uint32_t chunk_bytes = kDefaultChunkBytes;
    uint32_t window = kDefaultWindow;
    bool closed = false;
    bool sender_done = false;
    bool receiver_done = false;
    bool abort_sent = false;
    bool abort_acked = false;
    std::string abort_code;
    uint32_t seq = 0;  // next send/expected receive sequence
    uint32_t recv_frames = 0;
    uint32_t allowed = 0;  // output: total frames the sidecar may send
    // input stream state: data/offset hold at most one host chunk until
    // chunkBytes-sized frames have been sent or credit runs out.
    std::string data;
    size_t offset = 0;
    bool input_eof = false;
    bool ready_notified = false;
    uint32_t credit = 0;
    // bytes result accumulation
    std::string bytes;
  };

  struct Call {
    uint64_t host_id = 0;
    uint64_t sidecar_id = 0;
    const plugin::CompiledOps::Entry *entry = nullptr;
    Value args;
    std::string body;
    std::map<std::string, uint32_t> port_streams;  // all ports -> stream ids
    std::map<uint32_t, std::unique_ptr<Stream>> streams;
    uint32_t bytes_stream = 0;
    bool dispatched = false;
    bool result_received = false;
    bool result_ok = false;
    bool cancelled = false;
    bool host_closed = false;
    uint64_t timeout_ms = 0;
  };

  std::map<uint64_t, std::unique_ptr<Call>> calls;
  std::map<uint64_t, uint64_t> sidecar_to_host;
  std::map<uint32_t, uint64_t> stream_to_call;
  std::deque<uint32_t> stream_tombstones;
  std::set<uint32_t> stream_tombstone_set;
  std::set<uint32_t> input_tombstone_set;

  int crash_count = 0;
  Clock::time_point crash_window_start{};
  Clock::time_point ready_since{};
  Clock::time_point retry_at{};

  explicit Impl(SupervisorConfig c, Callbacks b) : cfg(std::move(c)), cb(std::move(b)) {
    if (cfg.compiled) {
      uint32_t platform = ops::current_platform();
      for (const auto &kv : cfg.compiled->entries())
        if (kv.second->spec.platforms & platform) expected_ops.insert(kv.first);
    }
  }

  ~Impl() {
    // Supervisor::~Supervisor calls shutdown(); guard for safety.
    if (!shutting_down) shutdown_impl();
  }

  static std::string state_str(State s) {
    switch (s) {
      case State::Stopped: return "stopped";
      case State::Starting: return "starting";
      case State::Ready: return "ready";
      case State::Backoff: return "backoff";
      case State::Quarantined: return "quarantined";
      case State::Stopping: return "stopping";
    }
    return "unknown";
  }

  uint32_t active_pid = 0;

  void log(const std::string &level, const std::string &msg) {
    auto fn = cfg.log;
    auto post = cfg.post_main;
    if (!fn) return;
    std::string line = "plugin " + cfg.plugin + " (generation " + std::to_string(generation);
    if (active_pid) line += ", pid " + std::to_string(active_pid);
    line += "): " + msg;
    if (post) {
      if (!post([fn, level, line] { fn(level, line); })) fn(level, line);
    } else {
      fn(level, line);
    }
  }

  void post_fn(std::function<void()> fn) {
    if (!cfg.post_main || !cfg.post_main(std::move(fn))) {
      // No main thread (destruction/very early failure): drop safely.
    }
  }

  void add_tombstone_locked(uint32_t id, bool input = false) {
    if (!stream_tombstone_set.insert(id).second) {
      if (input) input_tombstone_set.insert(id);
      return;
    }
    stream_tombstones.push_back(id);
    if (input) input_tombstone_set.insert(id);
    while (stream_tombstones.size() > 256) {
      uint32_t old = stream_tombstones.front();
      stream_tombstone_set.erase(old);
      input_tombstone_set.erase(old);
      stream_tombstones.pop_front();
    }
  }

  void clear_call_locked(Call &c, bool tombstone_streams) {
    for (auto &kv : c.streams) {
      if (tombstone_streams) add_tombstone_locked(kv.first, kv.second->input);
      stream_to_call.erase(kv.first);
      active_streams = active_streams > 0 ? active_streams - 1 : 0;
    }
    c.streams.clear();
    c.port_streams.clear();
    if (c.sidecar_id) sidecar_to_host.erase(c.sidecar_id);
  }

  void erase_call_locked(uint64_t host_id, bool tombstone_streams) {
    auto it = calls.find(host_id);
    if (it == calls.end()) return;
    clear_call_locked(*it->second, tombstone_streams);
    calls.erase(it);
  }

  uint32_t alloc_stream_locked(Call &call, const std::string &port, bool input, const plugin::Op &model) {
    uint32_t id = next_stream++;
    if (next_stream == 0) next_stream = 1;
    auto s = std::make_unique<Stream>();
    s->id = id;
    s->port = port;
    s->input = input;
    s->chunk_bytes = model.stream_chunk_bytes;
    s->window = model.stream_window;
    if (!input) {
      s->allowed = model.stream_window;
    } else {
      s->credit = model.stream_window;
    }
    call.port_streams[port] = id;
    call.streams[id] = std::move(s);
    stream_to_call[id] = call.host_id;
    active_streams++;
    return id;
  }

  Stream *find_stream_locked(uint32_t id, Call **owner = nullptr) {
    auto it = stream_to_call.find(id);
    if (it == stream_to_call.end()) return nullptr;
    auto cit = calls.find(it->second);
    if (cit == calls.end()) return nullptr;
    auto sit = cit->second->streams.find(id);
    if (sit == cit->second->streams.end()) return nullptr;
    if (owner) *owner = cit->second.get();
    return sit->second.get();
  }

  bool enqueue_frame_locked(const std::shared_ptr<ProcessIo> &pio, bool control, uint8_t kind, uint8_t flags,
                            uint32_t stream, uint32_t seq, std::string_view payload) {
    if (!pio || pio->writer_stop) return false;
    std::string frame = encode_frame(kind, flags, stream, seq, payload);
    if (control) {
      if (pio->control_bytes + frame.size() > (4u << 20)) return false;
      pio->control_bytes += frame.size();
      pio->control_q.push_back(std::move(frame));
    } else {
      if (pio->binary_bytes + frame.size() > (16u << 20)) return false;
      pio->binary_bytes += frame.size();
      pio->binary_q.push_back(std::move(frame));
    }
    cv.notify_all();
    return true;
  }

  void enqueue_control_locked(const std::shared_ptr<ProcessIo> &pio, const Value &v) {
    enqueue_frame_locked(pio, true, kKindControl, 0, 0, 0, json::write(v));
  }

  void notify_input_ready_locked(Call &call, Stream &s, std::vector<std::function<void()>> &out) {
    if (s.ready_notified || s.closed || s.sender_done || s.input_eof || s.credit == 0 || s.offset < s.data.size())
      return;
    if (!cb.on_input_ready) return;
    s.ready_notified = true;
    uint64_t host_id = call.host_id;
    uint32_t sid = s.id;
    auto cbp = cb;
    out.push_back([cbp, host_id, sid] { cbp.on_input_ready(host_id, sid); });
  }

  void notify_input_closed_locked(Call &call, Stream &s, const std::string &code,
                                   std::vector<std::function<void()>> &out) {
    if (!cb.on_input_closed) return;
    uint64_t host_id = call.host_id;
    uint32_t sid = s.id;
    auto cbp = cb;
    out.push_back([cbp, host_id, sid, code] { cbp.on_input_closed(host_id, sid, code); });
  }

  void pump_inputs_locked(Call &call, const std::shared_ptr<ProcessIo> &pio,
                          std::vector<std::function<void()>> &out) {
    if (!pio || state != State::Ready || call.cancelled || call.host_closed) return;
    for (auto &kv : call.streams) {
      Stream &s = *kv.second;
      if (!s.input || s.closed || s.sender_done) continue;
      while (s.credit > 0 && !s.closed && !s.sender_done) {
        if (s.offset >= s.data.size()) {
          if (!s.input_eof) break;
          if (!enqueue_frame_locked(pio, false, kKindBinary, kFlagLast, s.id, s.seq, std::string_view()))
            break;
          s.seq++;
          s.credit--;
          s.sender_done = true;
          s.receiver_done = true;
          s.data.clear();
          s.offset = 0;
          notify_input_closed_locked(call, s, "", out);
          break;
        }
        size_t remaining = s.data.size() - s.offset;
        size_t take = remaining < s.chunk_bytes ? remaining : s.chunk_bytes;
        bool last = s.input_eof && s.offset + take >= s.data.size();
        const auto chunk = std::string_view(s.data).substr(s.offset, take);
        // The queue is bounded; if it is full now, keep the credit and
        // offset and let the writer drain it before pumping again.
        if (!enqueue_frame_locked(pio, false, kKindBinary, last ? kFlagLast : 0, s.id, s.seq,
                                  chunk))
          break;
        s.seq++;
        s.offset += take;
        s.credit--;
        if (last) {
          s.sender_done = true;
          s.receiver_done = true;
          s.data.clear();
          s.offset = 0;
          notify_input_closed_locked(call, s, "", out);
          break;
        }
        if (s.offset >= s.data.size()) {
          s.data.clear();
          s.offset = 0;
        }
      }
      if (!s.closed && !s.sender_done && !s.input_eof && s.credit > 0 && s.offset >= s.data.size())
        notify_input_ready_locked(call, s, out);
    }
  }

  std::string target_platform() const {
    if (cfg.target.rfind("windows", 0) == 0) return "windows";
    if (cfg.target.rfind("macos", 0) == 0) return "macos";
    if (cfg.target.rfind("android", 0) == 0) return "android";
    if (cfg.target.rfind("ios", 0) == 0) return "ios";
    return "linux";
  }

  void dispatch_call_locked(Call &call, const std::shared_ptr<ProcessIo> &pio,
                            std::vector<std::function<void()>> &out) {
    if (!pio || state != State::Ready || call.dispatched) return;
    if (call.sidecar_id == 0) {
      call.sidecar_id = next_sidecar_call++;
      if (call.sidecar_id > highest_sidecar_call) highest_sidecar_call = call.sidecar_id;
      sidecar_to_host[call.sidecar_id] = call.host_id;
    }
    Value env = Value::object();
    env.set("k", Value::string("call"));
    env.set("id", Value::number(static_cast<int64_t>(call.sidecar_id)));
    env.set("op", Value::string(call.entry->name));
    env.set("args", call.args);
    Value streams = Value::object();
    for (const auto &kv : call.port_streams) {
      auto it = call.streams.find(kv.second);
      if (it == call.streams.end()) continue;
      const Stream &s = *it->second;
      Value d = Value::object();
      d.set("id", Value::number(static_cast<int64_t>(s.id)));
      d.set("chunkBytes", Value::number(s.chunk_bytes));
      d.set("window", Value::number(s.window));
      streams.set(kv.first, std::move(d));
    }
    env.set("streams", std::move(streams));
    if (call.entry->model.has_timeout) env.set("timeoutMs", Value::number(call.entry->model.timeout_ms));
    enqueue_control_locked(pio, env);
    call.dispatched = true;
    pump_inputs_locked(call, pio, out);
    // An input stream may have been closed by the page while the sidecar was
    // still starting; deliver the abort after the call descriptor.
    for (auto &kv : call.streams) {
      Stream &s = *kv.second;
      if (!s.input || !s.closed || !s.abort_sent || s.abort_acked) continue;
      Value sc = Value::object();
      sc.set("k", Value::string("stream-close"));
      sc.set("stream", Value::number(static_cast<int64_t>(s.id)));
      sc.set("code", Value::string(s.abort_code.empty() ? "E_CANCELLED" : s.abort_code));
      enqueue_control_locked(pio, sc);
    }
  }

  void start_starter_locked(uint64_t gen);
  void verify_and_spawn(uint64_t gen);
  void start_failed(uint64_t gen, const std::string &code, const std::string &message);
  void reader_loop(std::shared_ptr<Impl> self, std::shared_ptr<ProcessIo> pio, uint64_t gen);
  void writer_loop(std::shared_ptr<Impl> self, std::shared_ptr<ProcessIo> pio, uint64_t gen);
  void stderr_loop(std::shared_ptr<Impl> self, std::shared_ptr<ProcessIo> pio, uint64_t gen);
  void handle_control(std::shared_ptr<Impl> self, const std::shared_ptr<ProcessIo> &pio, uint64_t gen,
                      Value &msg, std::vector<std::function<void()>> &out);
  void handle_binary(std::shared_ptr<Impl> self, const std::shared_ptr<ProcessIo> &pio, uint64_t gen,
                     const Header &h, std::string_view payload, std::vector<std::function<void()>> &out);
  void handle_exit(std::shared_ptr<Impl> self, std::shared_ptr<ProcessIo> pio, uint64_t gen, bool protocol,
                   const std::string &reason, const std::string &code, bool start_timeout = false);
  void fail_all_locked(const std::shared_ptr<ProcessIo> &pio, uint64_t gen, const std::string &code,
                       const std::string &message, std::vector<std::function<void()>> &out);
  void shutdown_impl();
};

void Supervisor::Impl::start_starter_locked(uint64_t gen) {
  state = State::Starting;
  io.reset();
  threads++;
  auto self = shared_from_this();
  std::thread([self, gen] { self->verify_and_spawn(gen); }).detach();
}

void Supervisor::Impl::verify_and_spawn(uint64_t gen) {
  std::string why;
  bool ok = verify_binary_file(cfg.binary_path, cfg.binary_size, cfg.binary_blake3, why);
  {
    std::lock_guard<std::mutex> lk(mu);
    if (shutting_down || gen != generation || state != State::Starting) {
      threads--;
      cv.notify_all();
      return;
    }
  }
  if (!ok) {
    std::string code = why.find("cannot open") != std::string::npos ? "E_NOT_FOUND" : "E_SIGNATURE";
    start_failed(gen, code, why);
    std::lock_guard<std::mutex> lk(mu);
    threads--;
    cv.notify_all();
    return;
  }
  auto pio = std::make_shared<ProcessIo>();
  std::string spawn_error;
  if (!spawn_sidecar(cfg, *pio, spawn_error)) {
    start_failed(gen, "E_IO", spawn_error);
    std::lock_guard<std::mutex> lk(mu);
    threads--;
    cv.notify_all();
    return;
  }
  auto self = shared_from_this();
  {
    std::lock_guard<std::mutex> lk(mu);
    if (shutting_down || gen != generation || state != State::Starting) {
      terminate_sidecar(*pio, true);
      reap_sidecar(*pio);
      threads--;
      cv.notify_all();
      return;
    }
    io = pio;
    threads += 3;
  }
  active_pid = static_cast<uint32_t>(pio->pid);
  log("info", "started");
  std::thread([self, pio, gen] { self->reader_loop(self, pio, gen); }).detach();
  std::thread([self, pio, gen] { self->writer_loop(self, pio, gen); }).detach();
  std::thread([self, pio, gen] { self->stderr_loop(self, pio, gen); }).detach();
  // Send hello as the first frame.
  Value hello = Value::object();
  hello.set("k", Value::string("hello"));
  hello.set("protocol", Value::number(cfg.abi));
  hello.set("runtime", Value::string(cfg.runtime_version));
  hello.set("target", Value::string(cfg.target));
  hello.set("plugin", Value::string(cfg.plugin));
  hello.set("pluginVersion", Value::string(cfg.version));
  Value app = Value::object();
  app.set("id", Value::string(cfg.app_id));
  app.set("version", Value::string(cfg.app_version));
  hello.set("app", std::move(app));
  Value paths = Value::object();
  paths.set("appData", Value::string(cfg.app_data));
  paths.set("resources", Value::string(cfg.resources));
  hello.set("paths", std::move(paths));
  Value limits = Value::object();
  limits.set("controlBytes", Value::number(kMaxControlBytes));
  limits.set("maxChunkBytes", Value::number(kMaxBinaryBytes));
  limits.set("maxStreamsPerCall", Value::number(8));
  limits.set("maxOpenStreams", Value::number(static_cast<int64_t>(kMaxStreams)));
  limits.set("maxInflightCalls", Value::number(static_cast<int64_t>(kMaxInflight)));
  hello.set("limits", std::move(limits));
  {
    std::lock_guard<std::mutex> lk(mu);
    if (io == pio) enqueue_control_locked(pio, hello);
    threads--;  // the starter thread is done; reader/writer/stderr remain
    cv.notify_all();
  }
  log("info", "handshake sent");
}

void Supervisor::Impl::start_failed(uint64_t gen, const std::string &code, const std::string &message) {
  std::vector<std::function<void()>> out;
  {
    std::lock_guard<std::mutex> lk(mu);
    if (gen != generation || state != State::Starting) return;
    state = State::Quarantined;
    log("error", "start failed: " + message);
    fail_all_locked(io, gen, code, message, out);
  }
  for (auto &fn : out) post_fn(std::move(fn));
}

void Supervisor::Impl::fail_all_locked(const std::shared_ptr<ProcessIo> &pio, uint64_t gen,
                                       const std::string &code, const std::string &message,
                                       std::vector<std::function<void()>> &out) {
  (void)pio;
  (void)gen;
  for (auto &kv : calls) {
    Call &c = *kv.second;
    if (!c.result_received) {
      CallResult r;
      r.ok = false;
      r.code = code;
      r.message = message;
      Value d = Value::object();
      d.set("plugin", Value::string(cfg.plugin));
      d.set("generation", Value::number(static_cast<int64_t>(generation)));
      r.details = std::move(d);
      uint64_t host_id = c.host_id;
      if (cb.on_result) out.push_back([cb = cb, host_id, r] { cb.on_result(host_id, r); });
    } else if (c.result_ok) {
      for (auto &skv : c.streams) {
        const Stream &s = *skv.second;
        if (!s.closed && !s.sender_done) {
          uint64_t host_id = c.host_id;
          uint32_t sid = s.id;
          if (s.input && cb.on_input_closed) {
            out.push_back([cb = cb, host_id, sid, code] { cb.on_input_closed(host_id, sid, code); });
          } else if (!s.input && cb.on_stream_error) {
            out.push_back([cb = cb, host_id, sid, code] { cb.on_stream_error(host_id, sid, code); });
          }
        }
      }
    }
  }
  for (auto &kv : calls) clear_call_locked(*kv.second, true);
  calls.clear();
  sidecar_to_host.clear();
}

void Supervisor::Impl::handle_exit(std::shared_ptr<Impl> self, std::shared_ptr<ProcessIo> pio, uint64_t gen,
                                   bool protocol, const std::string &reason, const std::string &code,
                                   bool start_timeout) {
  std::vector<std::function<void()>> out;
  std::shared_ptr<ProcessIo> was_io;
  {
    std::lock_guard<std::mutex> lk(mu);
    if (gen != generation || io != pio || pio->failed) return;
    pio->failed = true;
    was_io = pio;
    auto now = Clock::now();
    bool stopping = shutting_down || state == State::Stopping;
    if (stopping) {
      state = State::Stopped;
      fail_all_locked(pio, gen, "E_CANCELLED", "sidecar stopped", out);
      active_pid = 0;
      pio->writer_stop = true;
      cv.notify_all();
      // threads are decremented by the loops; starter already finished.
      // Do not close the pipes here: the stderr and writer loops may still be
      // using them, and a closed descriptor can be reused by another open.
      // The loops see writer_stop within one poll interval and the last
      // reference to ProcessIo closes the pipes.
    } else {
      if (protocol) {
        state = State::Quarantined;
        log("error", "protocol violation: " + reason);
      } else if (start_timeout) {
        state = State::Quarantined;
        log("error", "start failed: " + reason);
      } else {
        if (state == State::Ready && now - ready_since >= std::chrono::seconds(60)) crash_count = 0;
        if (now - crash_window_start > std::chrono::seconds(60)) {
          crash_window_start = now;
          crash_count = 0;
        }
        crash_count++;
        if (crash_count >= 5) {
          state = State::Quarantined;
          log("error", "quarantined after repeated crashes");
        } else {
          state = State::Backoff;
          uint32_t base = cfg.backoff_base_ms ? cfg.backoff_base_ms : 250;
          uint64_t delay = base;
          for (int i = 1; i < crash_count && delay < 30000; i++) delay *= 2;
          if (delay > 30000) delay = 30000;
          retry_at = now + std::chrono::milliseconds(delay);
          log("warn", "sidecar ended: " + reason + "; restart after " + std::to_string(delay) + " ms");
        }
      }
      fail_all_locked(pio, gen, (protocol || start_timeout) ? code : kErrPluginCrashed,
                      (protocol || start_timeout) ? reason : ("sidecar process ended: " + reason), out);
      io.reset();
      active_pid = 0;
      pio->writer_stop = true;
      cv.notify_all();
      pio->control_q.clear();
      pio->binary_q.clear();
    }
  }
  for (auto &fn : out) post_fn(std::move(fn));
  if (!was_io) return;
  // Reap the child; kill the process group if it is still alive.
  reap_sidecar(*was_io);
  // Wake any waiting reader/writer; closing pipe fds is safe after they stop.
  cv.notify_all();
}

void Supervisor::Impl::writer_loop(std::shared_ptr<Impl> self, std::shared_ptr<ProcessIo> pio, uint64_t gen) {
#if !defined(_WIN32)
  sigset_t set;
  sigemptyset(&set);
  sigaddset(&set, SIGPIPE);
  pthread_sigmask(SIG_BLOCK, &set, nullptr);
#endif
  for (;;) {
    std::string frame;
    {
      std::unique_lock<std::mutex> lk(mu);
      cv.wait(lk, [&] {
        return pio->writer_stop || !pio->control_q.empty() || !pio->binary_q.empty() || gen != generation;
      });
      if (gen != generation || pio->failed) break;
      if (!pio->control_q.empty()) {
        frame = std::move(pio->control_q.front());
        pio->control_q.pop_front();
        pio->control_bytes -= frame.size();
      } else if (!pio->binary_q.empty()) {
        frame = std::move(pio->binary_q.front());
        pio->binary_q.pop_front();
        pio->binary_bytes -= frame.size();
      } else if (pio->writer_stop) {
        break;
      } else {
        continue;
      }
    }
    if (!write_all(pio->to_child, frame)) {
      self->handle_exit(self, pio, gen, false, "cannot write to sidecar stdin", kErrPluginCrashed);
      break;
    }
    {
      std::vector<std::function<void()>> out;
      {
        std::lock_guard<std::mutex> lk(mu);
        if (gen == generation && !pio->failed && state == State::Ready)
          for (auto &kv : calls)
            if (!kv.second->cancelled && kv.second->dispatched) pump_inputs_locked(*kv.second, pio, out);
      }
      for (auto &fn : out) post_fn(std::move(fn));
    }
  }
  {
    std::lock_guard<std::mutex> lk(mu);
    threads--;
    cv.notify_all();
  }
}

void Supervisor::Impl::stderr_loop(std::shared_ptr<Impl> self, std::shared_ptr<ProcessIo> pio, uint64_t gen) {
  std::string line;
  auto last_emit = Clock::now();
  size_t emitted = 0;
  std::array<char, 4096> buf;
  for (;;) {
    {
      std::lock_guard<std::mutex> lk(mu);
      if (pio->writer_stop || gen != generation || shutting_down) break;
    }
    int n = read_some(pio->err_child, buf.data(), buf.size(), 200);
    if (n == -3) continue;
    if (n <= 0) break;
    for (char c : std::string_view(buf.data(), static_cast<size_t>(n))) {
      if (c == '\n') {
        auto now = Clock::now();
        if (now - last_emit >= std::chrono::seconds(1)) {
          last_emit = now;
          emitted = 0;
        }
        if (emitted < (64u << 10)) {
          std::string text = line.size() > 8192 ? line.substr(0, 8192) + " [truncated]" : line;
          emitted += text.size();
          if (cfg.log) {
            auto fn = cfg.log;
            std::string full = "plugin " + cfg.plugin + " stderr: " + text;
            post_fn([fn, full] { fn("info", full); });
          }
        }
        line.clear();
      } else if (line.size() < 8192) {
        line.push_back(c);
      }
    }
  }
  {
    std::lock_guard<std::mutex> lk(mu);
    threads--;
    cv.notify_all();
  }
}

void Supervisor::Impl::reader_loop(std::shared_ptr<Impl> self, std::shared_ptr<ProcessIo> pio, uint64_t gen) {
  auto start = Clock::now();
  bool welcomed = false;
  for (;;) {
    bool handshake_timeout = false;
    {
      std::lock_guard<std::mutex> lk(mu);
      if (pio->failed || gen != generation || shutting_down) break;
      handshake_timeout = state == State::Starting &&
                          Clock::now() - start > std::chrono::milliseconds(cfg.handshake_timeout_ms
                                                                              ? cfg.handshake_timeout_ms
                                                                              : kHandshakeTimeoutMs);
    }
    if (handshake_timeout) {
      self->handle_exit(self, pio, gen, false, "handshake timeout", "E_TIMEOUT", true);
      break;
    }
    std::array<char, kHeaderSize> hb;
    int r = read_exact(pio->from_child, hb, 200, nullptr);
    if (r == -3) continue;  // poll timeout; re-check state/timeout
    if (r == -2) break;
    if (r <= 0) {
      std::string reason = r == 0 ? "sidecar stdout closed" : "cannot read sidecar stdout";
      self->handle_exit(self, pio, gen, false, reason, kErrPluginCrashed);
      break;
    }
    Header h;
    std::string err;
    if (!decode_header(std::string_view(hb.data(), hb.size()), h, err)) {
      self->handle_exit(self, pio, gen, true, "bad frame header: " + err, kErrProtocol);
      break;
    }
    std::string payload(h.length, '\0');
    if (h.length) {
      int pr = read_exact(pio->from_child, payload, 2000, nullptr);
      if (pr <= 0) {
        self->handle_exit(self, pio, gen, false, pr == 0 ? "sidecar stdout closed mid-frame" : "cannot read sidecar frame",
                          kErrPluginCrashed);
        break;
      }
    }
    std::vector<std::function<void()>> out;
    bool protocol = false;
    std::string perr;
    if (h.kind == kKindControl) {
      Value msg;
      if (!parse_control(payload, msg, perr)) {
        protocol = true;
      } else {
        const Value *k = msg.get("k");
        if (!welcomed) {
          if (!k || !k->is_string() || k->text() != "welcome") {
            perr = "first sidecar frame must be welcome";
            protocol = true;
          }
        }
        if (!protocol) {
          handle_control(self, pio, gen, msg, out);
          {
            std::lock_guard<std::mutex> lk(mu);
            if (state == State::Ready && !welcomed) welcomed = true;
            if (pio->failed || io != pio || gen != generation) {
              for (auto &fn : out) post_fn(std::move(fn));
              break;
            }
          }
        }
      }
    } else {
      {
        std::lock_guard<std::mutex> lk(mu);
        if (state != State::Ready) {
          protocol = true;
          perr = "binary frame before handshake completed";
        }
      }
      if (!protocol) handle_binary(self, pio, gen, h, payload, out);
    }
    for (auto &fn : out) post_fn(std::move(fn));
    if (protocol) {
      self->handle_exit(self, pio, gen, true, perr, kErrProtocol);
      break;
    }
    {
      std::lock_guard<std::mutex> lk(mu);
      if (pio->failed || io != pio || gen != generation) break;
    }
  }
  {
    std::lock_guard<std::mutex> lk(mu);
    threads--;
    cv.notify_all();
  }
}

void Supervisor::Impl::handle_control(std::shared_ptr<Impl> self, const std::shared_ptr<ProcessIo> &pio,
                                      uint64_t gen, Value &msg, std::vector<std::function<void()>> &out) {
  (void)self;
  const Value *k = msg.get("k");
  if (!k || !k->is_string()) {
    handle_exit(self, pio, gen, true, "control message without k", kErrProtocol);
    return;
  }
  const std::string &kind = k->text();
  std::string err;
  if (kind == "welcome") {
    bool duplicate = false;
    {
      std::lock_guard<std::mutex> lk(mu);
      if (gen != generation) return;
      duplicate = state != State::Starting;
    }
    if (duplicate) {
      handle_exit(self, pio, gen, true, "duplicate welcome", kErrProtocol);
      return;
    }
    if (!only_keys(msg, {"k", "protocol", "plugin", "pluginVersion", "ops"}, err)) {
      handle_exit(self, pio, gen, true, "welcome: " + err, kErrProtocol);
      return;
    }
    uint64_t protocol = 0;
    const Value *plugin = msg.get("plugin"), *pv = msg.get("pluginVersion"), *opsv = msg.get("ops");
    if (!get_u64(msg, "protocol", protocol) || static_cast<int>(protocol) != cfg.abi || !plugin || !plugin->is_string() ||
        plugin->text() != cfg.plugin || !pv || !pv->is_string() || pv->text() != cfg.version || !opsv ||
        !opsv->is_array()) {
      handle_exit(self, pio, gen, true, "welcome identity or protocol mismatch", kErrProtocol);
      return;
    }
    std::vector<std::string> advertised;
    for (const auto &x : opsv->items()) {
      if (!x.is_string()) {
        handle_exit(self, pio, gen, true, "welcome ops must be strings", kErrProtocol);
        return;
      }
      advertised.push_back(x.text());
    }
    std::vector<std::string> expected(expected_ops.begin(), expected_ops.end());
    std::vector<std::string> sorted = advertised;
    std::sort(sorted.begin(), sorted.end());
    if (sorted != advertised || sorted != expected) {
      handle_exit(self, pio, gen, true, "welcome ops set does not match the declared operations for this target",
                  kErrProtocol);
      return;
    }
    {
      std::lock_guard<std::mutex> lk(mu);
      if (gen != generation || state != State::Starting) return;
      state = State::Ready;
      ready_since = Clock::now();
      for (auto &kv : calls)
        if (!kv.second->dispatched) dispatch_call_locked(*kv.second, pio, out);
    }
    log("info", "sidecar ready");
    return;
  }
  {
    std::unique_lock<std::mutex> lk(mu);
    if (gen != generation || state != State::Ready) return;
    auto fail = [&](const std::string &why) {
      lk.unlock();
      handle_exit(self, pio, gen, true, why, kErrProtocol);
    };
    if (kind == "result") {
      if (!only_keys(msg, {"k", "id", "ok", "value", "error"}, err)) {
        fail("result: " + err);
        return;
      }
      uint64_t sid = 0;
      if (!get_u64(msg, "id", sid) || sid == 0) {
        fail("result has invalid id");
        return;
      }
      auto sit = sidecar_to_host.find(sid);
      if (sit == sidecar_to_host.end()) {
        fail("result for unknown call id");
        return;
      }
      auto cit = calls.find(sit->second);
      if (cit == calls.end()) {
        fail("result for missing call");
        return;
      }
      Call &c = *cit->second;
      if (c.result_received) {
        fail("duplicate result");
        return;
      }
      if (c.cancelled) {
        clear_call_locked(c, true);
        calls.erase(cit);
        return;
      }
      const Value *okv = msg.get("ok");
      if (!okv || !okv->is_bool()) {
        fail("result ok must be boolean");
        return;
      }
      bool ok = okv->as_bool();
      if (ok) {
        if (msg.get("error")) {
          fail("successful result has error");
          return;
        }
        const Value *val = msg.get("value");
        Value value = val ? *val : Value();
        if (c.entry->model.returns_bytes) {
          if (!value.is_null()) {
            fail("bytes result has a value");
            return;
          }
          auto bs = c.streams.find(c.bytes_stream);
          if (bs == c.streams.end() || !bs->second->sender_done) {
            fail("successful bytes result before $bytes LAST");
            return;
          }
        } else {
          std::string why;
          if (val == nullptr) {
            // Object results with fields need a value; validate catches it.
            value = Value();
          }
          if (!c.entry->validate_result_json(value, why)) {
            fail("result schema mismatch: " + why);
            return;
          }
        }
        CallResult res;
        res.ok = true;
        if (c.entry->model.returns_bytes) {
          res.bytes = c.streams[c.bytes_stream]->bytes;
          res.value = Value();
        } else {
          res.value = std::move(value);
        }
        c.result_received = true;
        c.result_ok = true;
        uint64_t host_id = c.host_id;
        if (cb.on_result) out.push_back([cb = cb, host_id, res] { cb.on_result(host_id, res); });
        return;
      }
      // Error result.
      if (msg.get("value")) {
        fail("error result has value");
        return;
      }
      const Value *ev = msg.get("error");
      if (!ev || !ev->is_object() || !only_keys(*ev, {"code", "message", "details"}, err)) {
        fail("error result has invalid error object");
        return;
      }
      const Value *codev = ev->get("code"), *msgv = ev->get("message");
      if (!codev || !codev->is_string() || !valid_error_code(codev->text())) {
        fail("error result has invalid code");
        return;
      }
      std::string message = msgv && msgv->is_string() ? msgv->text() : std::string();
      if (message.size() > 4096) message.resize(4096);
      CallResult res;
      res.ok = false;
      res.code = codev->text();
      res.message = message;
      res.details = ev->get("details") ? *ev->get("details") : Value();
      c.result_received = true;
      c.result_ok = false;
      for (auto &skv : c.streams) {
        Stream &s = *skv.second;
        s.closed = true;
        s.sender_done = true;
        add_tombstone_locked(s.id, s.input);
      }
      uint64_t host_id = c.host_id;
      if (cb.on_result) out.push_back([cb = cb, host_id, res] { cb.on_result(host_id, res); });
      return;
    }
    if (kind == "event") {
      if (!only_keys(msg, {"k", "call", "name", "payload"}, err)) {
        fail("event: " + err);
        return;
      }
      uint64_t sid = 0;
      if (!get_u64(msg, "call", sid) || sid == 0) {
        fail("event has invalid call id");
        return;
      }
      auto sit = sidecar_to_host.find(sid);
      if (sit == sidecar_to_host.end()) {
        if (sid <= highest_sidecar_call) return;  // late event for a closed context
        fail("event for never-dispatched call id");
        return;
      }
      Call &c = *calls[sit->second];
      if (c.host_closed || c.cancelled || (c.result_received && !c.result_ok)) return;
      if (c.result_received && c.result_ok) {
        bool open = false;
        for (auto &skv : c.streams) {
          const Stream &s = *skv.second;
          if (!s.input && !s.sender_done && !s.closed) open = true;
        }
        if (!open && !c.entry->model.body) return;  // context closed with the result
      }
      const Value *namev = msg.get("name");
      if (!namev || !namev->is_string()) {
        fail("event has invalid name");
        return;
      }
      Value payload = msg.get("payload") ? *msg.get("payload") : Value();
      std::string why;
      if (!cfg.compiled || !cfg.compiled->validate_event(namev->text(), payload, why)) {
        fail("invalid event: " + why);
        return;
      }
      uint64_t host_id = c.host_id;
      std::string name = namev->text();
      if (cb.on_event) out.push_back([cb = cb, host_id, name, payload] { cb.on_event(host_id, name, payload); });
      return;
    }
    if (kind == "stream-credit") {
      if (!only_keys(msg, {"k", "stream", "n"}, err)) {
        fail("stream-credit: " + err);
        return;
      }
      uint64_t st = 0, n = 0;
      if (!get_u64(msg, "stream", st) || !get_u64(msg, "n", n) || st == 0 || n == 0 || n > 16) {
        fail("stream-credit has invalid fields");
        return;
      }
      Call *owner = nullptr;
      Stream *s = find_stream_locked(static_cast<uint32_t>(st), &owner);
      if (!s) {
        // Credits for input streams already closed/cancelled can be in flight
        // until the sidecar processes cancel/stream-close or its terminal
        // result arrives; bounded input tombstones absorb that race.
        if (input_tombstone_set.count(static_cast<uint32_t>(st))) return;
        fail("credit for a non-input or unknown stream");
        return;
      }
      if (!s->input) {
        fail("credit for a non-input or closed stream");
        return;
      }
      if (owner->cancelled) return;
      if (s->closed) {
        // A credit sent before the sidecar processed our stream-close or call
        // cancel can be in flight; absorb it until the close is acknowledged.
        if (s->abort_sent && !s->abort_acked) return;
        fail("credit for a closed stream");
        return;
      }
      if (s->credit + n > s->window) {
        fail("stream-credit exceeds the stream window");
        return;
      }
      s->credit += static_cast<uint32_t>(n);
      pump_inputs_locked(*owner, pio, out);
      return;
    }
    if (kind == "stream-close") {
      if (!only_keys(msg, {"k", "stream", "code", "message"}, err)) {
        fail("stream-close: " + err);
        return;
      }
      uint64_t st = 0;
      const Value *codev = msg.get("code");
      if (!get_u64(msg, "stream", st) || st == 0 || !codev || !codev->is_string() || !valid_error_code(codev->text())) {
        fail("stream-close has invalid fields");
        return;
      }
      Call *owner = nullptr;
      Stream *s = find_stream_locked(static_cast<uint32_t>(st), &owner);
      if (!s) {
        if (stream_tombstone_set.count(static_cast<uint32_t>(st))) return;  // abort acknowledgement race
        fail("stream-close for unknown stream");
        return;
      }
      if (owner->cancelled) return;
      if (s->input) {
        if (s->abort_sent) {
          if (!s->abort_acked) {
            s->abort_acked = true;
            s->closed = true;
            return;
          }
          fail("duplicate stream-close");
          return;
        }
        if (s->closed) {
          fail("duplicate stream-close");
          return;
        }
        bool was_done = s->sender_done;
        s->closed = true;
        s->sender_done = true;
        s->receiver_done = true;
        s->ready_notified = false;
        s->data.clear();
        s->offset = 0;
        add_tombstone_locked(s->id, true);
        Value ack = Value::object();
        ack.set("k", Value::string("stream-close"));
        ack.set("stream", Value::number(static_cast<int64_t>(s->id)));
        ack.set("code", Value::string(codev->text()));
        enqueue_control_locked(pio, ack);
        if (!was_done && cb.on_input_closed) {
          uint64_t host_id = owner->host_id;
          uint32_t sid = s->id;
          std::string code = codev->text();
          out.push_back([cb = cb, host_id, sid, code] { cb.on_input_closed(host_id, sid, code); });
        }
        return;
      }
      if (s->abort_sent && !s->abort_acked) {
        s->abort_acked = true;
        s->closed = true;
        add_tombstone_locked(s->id);
        return;
      }
      if (s->closed) {
        fail("duplicate stream-close");
        return;
      }
      s->closed = true;
      s->sender_done = true;
      s->abort_code = codev->text();
      add_tombstone_locked(s->id);
      Value ack = Value::object();
      ack.set("k", Value::string("stream-close"));
      ack.set("stream", Value::number(static_cast<int64_t>(s->id)));
      ack.set("code", Value::string(s->abort_code));
      enqueue_control_locked(pio, ack);
      uint64_t host_id = owner->host_id;
      uint32_t sid = s->id;
      std::string code = s->abort_code;
      if (cb.on_stream_error) out.push_back([cb = cb, host_id, sid, code] { cb.on_stream_error(host_id, sid, code); });
      return;
    }
    fail("unexpected sidecar control message \"" + kind + "\"");
  }
}

void Supervisor::Impl::handle_binary(std::shared_ptr<Impl> self, const std::shared_ptr<ProcessIo> &pio, uint64_t gen,
                                     const Header &h, std::string_view payload,
                                     std::vector<std::function<void()>> &out) {
  (void)self;
  std::unique_lock<std::mutex> lk(mu);
  if (gen != generation || state != State::Ready) return;
  auto fail = [&](const std::string &why) {
    lk.unlock();
    handle_exit(self, pio, gen, true, why, kErrProtocol);
  };
  Call *owner = nullptr;
  Stream *s = find_stream_locked(h.stream, &owner);
  if (!s) {
    if (stream_tombstone_set.count(h.stream)) return;  // late frame in an abort/close race
    fail("binary frame for unknown stream id");
    return;
  }
  if (s->closed) {
    if (s->abort_sent && !s->abort_acked) return;  // in flight before the abort reached the sidecar
    fail("binary frame for a closed stream");
    return;
  }
  if (s->input) {
    fail("binary frame for input stream");
    return;
  }
  if (owner->cancelled) return;
  if (s->sender_done) {
    fail("binary frame after LAST");
    return;
  }
  const bool last = (h.flags & kFlagLast) != 0;
  if (h.seq != s->seq) {
    fail("binary stream sequence gap");
    return;
  }
  if (payload.size() > s->chunk_bytes) {
    fail("binary chunk exceeds chunkBytes");
    return;
  }
  if (s->recv_frames >= s->allowed) {
    fail("binary stream credit exceeded");
    return;
  }
  s->seq++;
  s->recv_frames++;
  if (s->id == owner->bytes_stream) {
    if (s->bytes.size() + payload.size() > kMaxBytesResult) {
      fail("bytes result exceeds the 256 MiB limit");
      return;
    }
    s->bytes.append(payload.data(), payload.size());
    if (last) {
      s->sender_done = true;
    } else {
      // Consumed into the bounded bytes buffer: return a credit so larger
      // whole-result payloads continue within the window.
      s->allowed++;
      Value cr = Value::object();
      cr.set("k", Value::string("stream-credit"));
      cr.set("stream", Value::number(static_cast<int64_t>(s->id)));
      cr.set("n", Value::number(1));
      enqueue_control_locked(pio, cr);
    }
    return;
  }
  std::string data(payload.data(), payload.size());
  if (last) s->sender_done = true;
  uint64_t host_id = owner->host_id;
  uint32_t sid = s->id;
  if (cb.on_chunk) out.push_back([cb = cb, host_id, sid, data, last] { cb.on_chunk(host_id, sid, std::move(data), last); });
}

void Supervisor::Impl::shutdown_impl() {
  std::shared_ptr<ProcessIo> pio;
  {
    std::lock_guard<std::mutex> lk(mu);
    if (shutting_down) return;
    shutting_down = true;
    pio = io;
    state = State::Stopping;
    if (pio && !pio->failed) {
      Value sd = Value::object();
      sd.set("k", Value::string("shutdown"));
      sd.set("deadlineMs", Value::number(cfg.shutdown_grace_ms));
      enqueue_control_locked(pio, sd);
    }
    cv.notify_all();
  }
  // Wait for the process to exit or the grace period to end.
  auto deadline = Clock::now() + std::chrono::milliseconds(cfg.shutdown_grace_ms ? cfg.shutdown_grace_ms : 2000);
  for (;;) {
    std::unique_lock<std::mutex> lk(mu);
    if (!io || io->failed || state == State::Stopped) break;
    if (Clock::now() >= deadline) break;
    cv.wait_until(lk, std::min(deadline, Clock::now() + std::chrono::milliseconds(50)));
  }
  {
    std::shared_ptr<ProcessIo> kill_io;
    {
      std::lock_guard<std::mutex> lk(mu);
      kill_io = io;
      if (kill_io && !kill_io->failed) {
        terminate_sidecar(*kill_io, false);
        kill_io->writer_stop = true;
        cv.notify_all();
      }
    }
    if (kill_io && !kill_io->failed) {
      auto kill_deadline = Clock::now() + std::chrono::milliseconds(500);
      for (;;) {
        std::unique_lock<std::mutex> lk(mu);
        if (!io || io->failed) break;
        if (Clock::now() >= kill_deadline) {
          terminate_sidecar(*kill_io, true);
          break;
        }
        cv.wait_until(lk, Clock::now() + std::chrono::milliseconds(20));
      }
    }
  }
  {
    std::unique_lock<std::mutex> lk(mu);
    if (io && !io->failed) {
      io->writer_stop = true;
      io->failed = true;
      terminate_sidecar(*io, true);
      reap_sidecar(*io);
      io.reset();
    }
    cv.notify_all();
    // Wait for detached reader/writer/stderr/starter threads to finish.
    auto wait_deadline = Clock::now() + std::chrono::seconds(3);
    while (threads > 0 && Clock::now() < wait_deadline)
      cv.wait_until(lk, std::min(wait_deadline, Clock::now() + std::chrono::milliseconds(50)));
    for (auto &kv : calls) clear_call_locked(*kv.second, false);
    calls.clear();
    sidecar_to_host.clear();
    state = State::Stopped;
    io.reset();
  }
}

// ---- public Supervisor ------------------------------------------------------------

Supervisor::Supervisor(SupervisorConfig cfg, Callbacks cb)
    : impl_(std::make_shared<Impl>(std::move(cfg), std::move(cb))) {}

Supervisor::~Supervisor() {
  if (impl_) impl_->shutdown_impl();
}

bool Supervisor::start_call(const plugin::CompiledOps::Entry &entry, const json::Value &args, const std::string &body,
                            uint64_t &call_id, StreamSetup &setup, CallError &err) {
  Impl &im = *impl_;
  setup = StreamSetup{};
  call_id = 0;
  std::unique_lock<std::mutex> lk(im.mu);
  auto now = Clock::now();
  if (im.shutting_down || im.state == Impl::State::Stopping) {
    err.code = "E_BUSY";
    err.message = "plugin is shutting down";
    return false;
  }
  if (im.state == Impl::State::Quarantined) {
    err.code = "E_BUSY";
    err.message = "plugin is quarantined after repeated failures";
    Value d = Value::object();
    d.set("plugin", Value::string(im.cfg.plugin));
    d.set("state", Value::string("quarantined"));
    err.details = std::move(d);
    return false;
  }
  if (im.state == Impl::State::Backoff) {
    if (now < im.retry_at) {
      err.code = "E_BUSY";
      err.message = "plugin restart is backing off";
      Value d = Value::object();
      d.set("plugin", Value::string(im.cfg.plugin));
      d.set("state", Value::string("backoff"));
      auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(im.retry_at - now).count();
      d.set("retryAfterMs", Value::number(static_cast<int64_t>(std::max<int64_t>(0, ms))));
      err.details = std::move(d);
      return false;
    }
    im.state = Impl::State::Stopped;
  }
  size_t active_calls = 0, call_tombstones = 0;
  for (const auto &kv : im.calls) {
    const Impl::Call &c = *kv.second;
    if (c.cancelled && c.host_closed && !c.result_received)
      call_tombstones++;
    else
      active_calls++;
  }
  if (call_tombstones >= im.cfg.max_call_tombstones) {
    auto pio = im.io;
    uint64_t gen = im.generation;
    bool has_io = pio && im.state == Impl::State::Ready;
    lk.unlock();
    if (has_io)
      impl_->handle_exit(impl_, pio, gen, true, "too many cancelled call tombstones; sidecar is unresponsive",
                         kErrProtocol);
    err.code = "E_PROTOCOL";
    err.message = "plugin is unresponsive to cancellation";
    return false;
  }
  if (active_calls >= kMaxInflight) {
    err.code = "E_LIMIT";
    err.message = "too many plugin calls in flight";
    return false;
  }
  size_t needed_streams = entry.model.output_streams.size() + entry.model.input_streams.size() +
                          (entry.model.returns_bytes ? 1 : 0) + (entry.model.body ? 1 : 0);
  if (im.active_streams + needed_streams > kMaxStreams) {
    err.code = "E_LIMIT";
    err.message = "too many open sidecar streams";
    return false;
  }
  auto call = std::make_unique<Impl::Call>();
  call->host_id = im.next_call++;
  call->entry = &entry;
  call->args = args;
  call->body = body;
  call->timeout_ms = entry.model.has_timeout ? entry.model.timeout_ms : 0;
  for (const auto &port : entry.model.output_streams) {
    uint32_t id = im.alloc_stream_locked(*call, port, false, entry.model);
    setup.output_streams[port] = id;
  }
  if (entry.model.returns_bytes) {
    call->bytes_stream = im.alloc_stream_locked(*call, "$bytes", false, entry.model);
    setup.bytes_stream = call->bytes_stream;
  }
  for (const auto &port : entry.model.input_streams) {
    uint32_t id = im.alloc_stream_locked(*call, port, true, entry.model);
    call->streams[id]->input_eof = false;
    setup.input_streams[port] = id;
  }
  if (entry.model.body) {
    uint32_t id = im.alloc_stream_locked(*call, "$body", true, entry.model);
    call->streams[id]->data = body;
    call->streams[id]->input_eof = true;
    setup.input_streams["$body"] = id;
  }
  call_id = call->host_id;
  Impl::Call *raw = call.get();
  im.calls[call_id] = std::move(call);
  if (im.state == Impl::State::Stopped) {
    im.generation++;
    im.start_starter_locked(im.generation);
  }
  std::vector<std::function<void()>> out;
  if (im.state == Impl::State::Ready && im.io) im.dispatch_call_locked(*raw, im.io, out);
  lk.unlock();
  for (auto &fn : out) im.post_fn(std::move(fn));
  return true;
}

void Supervisor::start_eager() {
  Impl &im = *impl_;
  std::lock_guard<std::mutex> lk(im.mu);
  if (im.shutting_down) return;
  if (im.state == Impl::State::Stopped) {
    im.generation++;
    im.start_starter_locked(im.generation);
  }
}

void Supervisor::cancel_call(uint64_t call_id) {
  Impl &im = *impl_;
  std::lock_guard<std::mutex> lk(im.mu);
  auto it = im.calls.find(call_id);
  if (it == im.calls.end()) return;
  Impl::Call &c = *it->second;
  if (c.cancelled) return;
  c.cancelled = true;
  if (!c.dispatched) {
    im.erase_call_locked(call_id, true);
    return;
  }
  for (auto &kv : c.streams) {
    Impl::Stream &s = *kv.second;
    if (s.closed) continue;
    s.closed = true;
    s.sender_done = true;
    s.ready_notified = false;
    if (s.input) {
      s.abort_sent = true;
      s.abort_acked = false;
      s.abort_code = "E_CANCELLED";
      s.data.clear();
      s.offset = 0;
    }
    im.add_tombstone_locked(s.id, s.input);
    if (!s.input && im.cb.on_stream_error && c.result_received && c.result_ok) {
      uint64_t host_id = c.host_id;
      uint32_t sid = s.id;
      // Runtime already closes its own page streams on cancellation; no
      // extra stream error callback is needed here.
      (void)host_id;
      (void)sid;
    }
  }
  if (c.dispatched && im.io && im.state == Impl::State::Ready) {
    Value cancel = Value::object();
    cancel.set("k", Value::string("cancel"));
    cancel.set("id", Value::number(static_cast<int64_t>(c.sidecar_id)));
    im.enqueue_control_locked(im.io, cancel);
  }
  if (c.host_closed && c.result_received) {
    im.erase_call_locked(call_id, true);
  }
}

void Supervisor::close_call(uint64_t call_id) {
  Impl &im = *impl_;
  std::lock_guard<std::mutex> lk(im.mu);
  auto it = im.calls.find(call_id);
  if (it == im.calls.end()) return;
  Impl::Call &c = *it->second;
  c.host_closed = true;
  if (c.cancelled && !c.result_received) {
    // Keep a bounded tombstone until the sidecar's terminal result arrives.
    for (auto &kv : c.streams) im.add_tombstone_locked(kv.first, kv.second->input);
    c.port_streams.clear();
    for (auto &kv : c.streams) im.stream_to_call.erase(kv.first);
    size_t removed = c.streams.size();
    c.streams.clear();
    im.active_streams = im.active_streams > removed ? im.active_streams - removed : 0;
    return;
  }
  im.erase_call_locked(call_id, true);
}

void Supervisor::grant_output_credit(uint64_t call_id, uint32_t stream_id, uint32_t n) {
  if (n == 0) return;
  Impl &im = *impl_;
  std::lock_guard<std::mutex> lk(im.mu);
  auto it = im.calls.find(call_id);
  if (it == im.calls.end()) return;
  Impl::Call &c = *it->second;
  auto sit = c.streams.find(stream_id);
  if (sit == c.streams.end() || sit->second->input) return;
  Impl::Stream &s = *sit->second;
  if (s.closed || s.sender_done || c.cancelled) return;
  if (c.result_received && !c.result_ok) return;
  if (s.allowed + n > s.recv_frames + s.window) return;  // host-side guard
  s.allowed += n;
  if (im.io && im.state == Impl::State::Ready) {
    Value cr = Value::object();
    cr.set("k", Value::string("stream-credit"));
    cr.set("stream", Value::number(static_cast<int64_t>(s.id)));
    cr.set("n", Value::number(static_cast<int64_t>(n)));
    im.enqueue_control_locked(im.io, cr);
  }
}

void Supervisor::close_output_stream(uint64_t call_id, uint32_t stream_id, const std::string &code) {
  Impl &im = *impl_;
  std::lock_guard<std::mutex> lk(im.mu);
  auto it = im.calls.find(call_id);
  if (it == im.calls.end()) return;
  Impl::Call &c = *it->second;
  auto sit = c.streams.find(stream_id);
  if (sit == c.streams.end() || sit->second->input) return;
  Impl::Stream &s = *sit->second;
  if (s.closed || s.sender_done) {
    if (s.sender_done) im.add_tombstone_locked(s.id);
    return;
  }
  s.abort_sent = true;
  s.closed = true;
  s.abort_code = code;
  if (im.io && im.state == Impl::State::Ready && !c.cancelled) {
    Value sc = Value::object();
    sc.set("k", Value::string("stream-close"));
    sc.set("stream", Value::number(static_cast<int64_t>(s.id)));
    sc.set("code", Value::string(code));
    im.enqueue_control_locked(im.io, sc);
  }
}

bool Supervisor::write_input_chunk(uint64_t call_id, uint32_t stream_id, std::string data, bool last, CallError &err) {
  Impl &im = *impl_;
  std::vector<std::function<void()>> out;
  std::unique_lock<std::mutex> lk(im.mu);
  auto it = im.calls.find(call_id);
  if (it == im.calls.end()) {
    err.code = "E_CANCELLED";
    err.message = "plugin call is closed";
    return false;
  }
  Impl::Call &c = *it->second;
  auto sit = c.streams.find(stream_id);
  if (sit == c.streams.end() || !sit->second->input) {
    err.code = "E_INVALID_ARGUMENT";
    err.message = "unknown input stream";
    return false;
  }
  Impl::Stream &s = *sit->second;
  if (s.closed || s.sender_done || s.input_eof || c.cancelled || c.host_closed) {
    err.code = "E_CANCELLED";
    err.message = "input stream is closed";
    return false;
  }
  if (data.size() > s.chunk_bytes) {
    err.code = "E_LIMIT";
    err.message = "input chunk exceeds chunkBytes";
    return false;
  }
  if (s.offset < s.data.size()) {
    err.code = "E_BUSY";
    err.message = "input chunk already pending";
    return false;
  }
  s.ready_notified = false;
  s.data = std::move(data);
  s.offset = 0;
  s.input_eof = last;
  if (c.dispatched && im.state == Impl::State::Ready && im.io) im.pump_inputs_locked(c, im.io, out);
  lk.unlock();
  for (auto &fn : out) im.post_fn(std::move(fn));
  return true;
}

void Supervisor::close_input_stream(uint64_t call_id, uint32_t stream_id, const std::string &code) {
  Impl &im = *impl_;
  std::lock_guard<std::mutex> lk(im.mu);
  auto it = im.calls.find(call_id);
  if (it == im.calls.end()) return;
  Impl::Call &c = *it->second;
  auto sit = c.streams.find(stream_id);
  if (sit == c.streams.end() || !sit->second->input) return;
  Impl::Stream &s = *sit->second;
  if (s.closed) return;
  if (s.sender_done) {
    s.closed = true;
    s.ready_notified = false;
    return;
  }
  s.closed = true;
  s.sender_done = true;
  s.ready_notified = false;
  s.data.clear();
  s.offset = 0;
  s.abort_sent = true;
  s.abort_acked = false;
  s.abort_code = code;
  if (im.io && im.state == Impl::State::Ready) {
    Value sc = Value::object();
    sc.set("k", Value::string("stream-close"));
    sc.set("stream", Value::number(static_cast<int64_t>(s.id)));
    sc.set("code", Value::string(code));
    im.enqueue_control_locked(im.io, sc);
  }
}

void Supervisor::shutdown() {
  if (impl_) impl_->shutdown_impl();
}

std::string Supervisor::state_name() const {
  std::lock_guard<std::mutex> lk(impl_->mu);
  return Impl::state_str(impl_->state);
}

uint64_t Supervisor::generation() const {
  std::lock_guard<std::mutex> lk(impl_->mu);
  return impl_->generation;
}

size_t Supervisor::call_count() const {
  std::lock_guard<std::mutex> lk(impl_->mu);
  return impl_->calls.size();
}

}  // namespace tureen::sidecar
