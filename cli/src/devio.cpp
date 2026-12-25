#include "devio.h"

#include <cerrno>
#include <array>
#include <cstdlib>
#include <cstring>

#include "common.h"
#include "../../runtime/src/safety/unsafe.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#else
#include <arpa/inet.h>
#include <dirent.h>
#include <netinet/in.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace tureen::cli::dio {

#if !defined(_WIN32)

namespace {
void set_cloexec(int fd) { ::fcntl(fd, F_SETFD, FD_CLOEXEC); }
void set_nonblock(int fd) { ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK); }

template <class Address>
sockaddr *socket_address(Address &addr) {
  // SAFETY: POSIX takes sockaddr pointers for both sockaddr_un and
  // sockaddr_in. Callers pass the matching family and concrete size.
  TUREEN_UNSAFE_BEGIN("POSIX socket address");
  return reinterpret_cast<sockaddr *>(&addr);
  TUREEN_UNSAFE_END();
}
}  // namespace

long read(int h, char *buf, size_t n) {
  for (;;) {
    ssize_t r = ::read(h, buf, n);
    if (r < 0 && errno == EINTR) continue;
    if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return -1;
    return r < 0 ? 0 : static_cast<long>(r);
  }
}

bool write_all(int h, std::string_view s) {
  while (!s.empty()) {
    ssize_t n = ::write(h, s.data(), s.size());
    if (n < 0 && errno == EINTR) continue;
    if (n < 0 && errno == EAGAIN) {
      pollfd p{h, POLLOUT, 0};
      if (::poll(&p, 1, 5000) <= 0) return false;
      continue;
    }
    if (n <= 0) return false;
    s.remove_prefix(static_cast<size_t>(n));
  }
  return true;
}

void close(int h) {
  if (h >= 0) ::close(h);
}

int poll(std::vector<PollItem> &items, int timeout_ms) {
  std::vector<pollfd> pf;
  pf.reserve(items.size());
  for (const auto &i : items) pf.push_back({i.h, POLLIN, 0});
  int n = ::poll(pf.data(), pf.size(), timeout_ms);
  if (n < 0) return errno == EINTR ? 0 : -1;
  for (size_t i = 0; i < items.size(); i++) items[i].ready = (pf[i].revents & (POLLIN | POLLHUP | POLLERR)) != 0;
  return n;
}

std::string endpoint(const std::string &dir, const std::string &id) { return join_path(dir, id + ".sock"); }

int listen(const std::string &path, std::string &error) {
  ::unlink(path.c_str());
  int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  if (fd < 0 || path.size() >= sizeof addr.sun_path) {
    if (fd >= 0) ::close(fd);
    error = "session socket path too long: " + path;
    return -1;
  }
  set_cloexec(fd);
  std::memcpy(&addr.sun_path[0], path.c_str(), path.size() + 1);
  mode_t old = ::umask(0177);
  int b = ::bind(fd, socket_address(addr), sizeof addr);
  ::umask(old);
  if (b != 0 || ::listen(fd, 16) != 0) {
    error = std::string("cannot listen on the session socket: ") + std::strerror(errno);
    ::close(fd);
    return -1;
  }
  set_nonblock(fd);
  return fd;
}

int accept(int listener) {
  int fd = ::accept(listener, nullptr, nullptr);
  if (fd >= 0) set_cloexec(fd);
  return fd;
}

int connect(const std::string &path, Pid, std::string &error) {
  int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd >= 0) set_cloexec(fd);
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  if (fd < 0 || path.size() >= sizeof addr.sun_path) {
    if (fd >= 0) ::close(fd);
    error = "bad session socket";
    return -1;
  }
  std::memcpy(&addr.sun_path[0], path.c_str(), path.size() + 1);
  if (::connect(fd, socket_address(addr), sizeof addr) != 0) {
    error = std::strerror(errno);
    ::close(fd);
    return -1;
  }
  return fd;
}

void remove_endpoint(const std::string &path) { ::unlink(path.c_str()); }

// fork + exec with stdout and stderr into a pipe. With `group`, the child
// leads a new session so the whole tree can be signalled (npm, node).
Pid spawn(const std::vector<std::string> &argv, const std::string &cwd,
          const std::vector<std::pair<std::string, std::string>> &env, bool group, int &out) {
  std::array<int, 2> p{};
  if (argv.empty() || ::pipe(p.data()) != 0) return -1;
  set_cloexec(p[0]);
  auto args = argv;
  std::vector<char *> av;
  for (auto &s : args) av.push_back(s.data());
  av.push_back(nullptr);
  pid_t pid = ::fork();
  if (pid < 0) {
    ::close(p[0]);
    ::close(p[1]);
    return -1;
  }
  if (pid == 0) {
    if (group) ::setsid();
    int devnull = ::open("/dev/null", O_RDONLY);
    if (devnull >= 0) ::dup2(devnull, 0);
    ::dup2(p[1], 1);
    ::dup2(p[1], 2);
    if (!cwd.empty() && ::chdir(cwd.c_str()) != 0) ::_exit(127);
    for (const auto &e : env) ::setenv(e.first.c_str(), e.second.c_str(), 1);
    ::signal(SIGPIPE, SIG_DFL);
    ::execv(av[0], av.data());
    ::_exit(127);
  }
  ::close(p[1]);
  set_nonblock(p[0]);
  out = p[0];
  return pid;
}

bool reap(Pid pid, int &code) {
  int status = 0;
  if (pid <= 0) return true;
  if (::waitpid(static_cast<pid_t>(pid), &status, WNOHANG) != static_cast<pid_t>(pid)) return false;
  code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
  return true;
}

void terminate(Pid pid, bool group, bool force) {
  if (pid <= 0) return;
  ::kill(group ? -static_cast<pid_t>(pid) : static_cast<pid_t>(pid), force ? SIGKILL : SIGTERM);
}

bool alive(Pid pid) { return ::kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM; }
Pid self() { return ::getpid(); }
Pid parent() { return ::getppid(); }
void sleep_ms(int ms) { ::usleep(static_cast<useconds_t>(ms) * 1000); }

int free_loopback_port() {
  int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return 0;
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  a.sin_port = 0;
  socklen_t len = sizeof a;
  int port = 0;
  if (::bind(fd, socket_address(a), sizeof a) == 0 &&
      ::getsockname(fd, socket_address(a), &len) == 0)
    port = ntohs(a.sin_port);
  ::close(fd);
  return port;
}

bool port_open(int port) {
  int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return false;
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  a.sin_port = htons(static_cast<uint16_t>(port));
  bool ok = ::connect(fd, socket_address(a), sizeof a) == 0;
  ::close(fd);
  return ok;
}

std::vector<DirEntry> read_dir(const std::string &dir) {
  std::vector<DirEntry> out;
  DIR *d = ::opendir(dir.c_str());
  if (!d) return out;
  while (dirent *e = ::readdir(d)) {
    DirEntry x;
    x.name = &e->d_name[0];
    if (x.name == "." || x.name == "..") continue;
    struct stat st {};
    if (::lstat(join_path(dir, x.name).c_str(), &st) != 0) continue;
    x.is_dir = S_ISDIR(st.st_mode);
    x.is_file = S_ISREG(st.st_mode);
#if defined(__APPLE__)
    x.mtime_ms = int64_t(st.st_mtimespec.tv_sec) * 1000 + st.st_mtimespec.tv_nsec / 1000000;
#else
    x.mtime_ms = int64_t(st.st_mtim.tv_sec) * 1000 + st.st_mtim.tv_nsec / 1000000;
#endif
    x.size = static_cast<int64_t>(st.st_size);
    out.push_back(std::move(x));
  }
  ::closedir(d);
  return out;
}

bool private_dir(const std::string &base, std::string &error) {
  if (::mkdir(base.c_str(), 0700) != 0 && errno != EEXIST) {
    error = "cannot create " + base + ": " + std::strerror(errno);
    return false;
  }
  struct stat st {};
  if (::lstat(base.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::getuid() ||
      (st.st_mode & 0077) != 0) {
    error = base + " must be a directory owned by this user with mode 0700";
    return false;
  }
  return true;
}

Detached detach(const std::vector<std::string> &, const std::string &log_path, int timeout_ms) {
  Detached d;
  std::array<int, 2> p{};
  if (::pipe(p.data()) != 0) {
    d.error = "pipe failed";
    return d;
  }
  std::fflush(stdout);
  pid_t pid = ::fork();
  if (pid < 0) {
    ::close(p[0]);
    ::close(p[1]);
    d.error = "fork failed";
    return d;
  }
  if (pid > 0) {
    d.parent = true;
    ::close(p[1]);
    char c;
    int64_t deadline = now_ms() + timeout_ms;
    while (now_ms() < deadline) {
      pollfd pf{p[0], POLLIN, 0};
      if (::poll(&pf, 1, 500) <= 0) continue;
      ssize_t n = ::read(p[0], &c, 1);
      if (n <= 0 || c == '\n') break;
      d.line += c;
    }
    ::close(p[0]);
    return d;
  }
  ::close(p[0]);
  ::setsid();
  int lf = ::open(log_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  int nul = ::open("/dev/null", O_RDONLY);
  if (nul >= 0) ::dup2(nul, 0);
  if (lf >= 0) {
    ::dup2(lf, 1);
    ::dup2(lf, 2);
  }
  d.ready = p[1];
  set_cloexec(p[1]);
  return d;
}

#else  // _WIN32

namespace {

// ---- handle table ----

struct Entry {
  bool listener = false;
  HANDLE h = INVALID_HANDLE_VALUE;  // streams
  bool overlapped = false;
  bool readable = true;
  std::string buf;
  bool eof = false;
  std::atomic<bool> done{false};  // the worker thread returned
  std::thread th;
  // The worker's own thread handle, for CancelSynchronousIo (portable:
  // std::thread::native_handle is not a HANDLE with every toolchain).
  std::atomic<HANDLE> thread{nullptr};
  // listeners
  std::deque<HANDLE> waiting;
  HANDLE stop = nullptr;
  std::string name;
  PSECURITY_DESCRIPTOR sd = nullptr;
};

std::mutex g_mu;
std::condition_variable g_cv;
std::map<int, std::shared_ptr<Entry>> g_table;
int g_next = 3;

std::shared_ptr<Entry> find(int h) {
  auto it = g_table.find(h);
  return it == g_table.end() ? nullptr : it->second;
}

void reader(std::shared_ptr<Entry> e) {
  HANDLE self_thread = nullptr;
  if (DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &self_thread,
                      THREAD_TERMINATE, FALSE, 0))
    e->thread = self_thread;
  std::string chunk(65536, '\0');
  HANDLE ev = e->overlapped ? CreateEventW(nullptr, TRUE, FALSE, nullptr) : nullptr;
  for (;;) {
    DWORD n = 0;
    BOOL ok = FALSE;
    if (e->overlapped) {
      OVERLAPPED ov{};
      ov.hEvent = ev;
      ResetEvent(ev);
      ok = ReadFile(e->h, chunk.data(), static_cast<DWORD>(chunk.size()), nullptr, &ov);
      if (ok || GetLastError() == ERROR_IO_PENDING) ok = GetOverlappedResult(e->h, &ov, &n, TRUE);
    } else {
      ok = ReadFile(e->h, chunk.data(), static_cast<DWORD>(chunk.size()), &n, nullptr);
    }
    DWORD err = ok ? 0 : GetLastError();
    std::lock_guard<std::mutex> lock(g_mu);
    if (ok || err == ERROR_MORE_DATA) e->buf.append(chunk.data(), n);
    if ((!ok && err != ERROR_MORE_DATA) || e->buf.size() > (64u << 20)) {
      e->eof = true;
      g_cv.notify_all();
      break;
    }
    if (n) g_cv.notify_all();
  }
  if (ev) CloseHandle(ev);
  e->done = true;
}

int add(std::shared_ptr<Entry> e) {
  std::lock_guard<std::mutex> lock(g_mu);
  int id = g_next++;
  g_table[id] = e;
  return id;
}

int add_stream(HANDLE h, bool overlapped, bool readable) {
  auto e = std::make_shared<Entry>();
  e->h = h;
  e->overlapped = overlapped;
  e->readable = readable;
  if (!readable) e->done = true;
  int id = add(e);
  if (readable) e->th = std::thread(reader, e);
  return id;
}

// The string SID of the user running this process.
const std::string &user_sid() {
  static const std::string sid = [] {
    std::string out;
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return out;
    DWORD len = 0;
    GetTokenInformation(tok, TokenUser, nullptr, 0, &len);
    std::string buf(len, '\0');
    char *str = nullptr;
    if (len && GetTokenInformation(tok, TokenUser, buf.data(), len, &len) &&
        ConvertSidToStringSidA(reinterpret_cast<TOKEN_USER *>(buf.data())->User.Sid, &str)) {
      out = str;
      LocalFree(str);
    }
    CloseHandle(tok);
    return out;
  }();
  return sid;
}

// Only the current user, with full access; no inherited entries. `flags`:
// SDDL inheritance flags for directories ("OICI"), empty for pipes.
PSECURITY_DESCRIPTOR user_only(const char *flags) {
  if (user_sid().empty()) return nullptr;
  std::string sddl = std::string("D:P(A;") + flags + ";GA;;;" + user_sid() + ")";
  PSECURITY_DESCRIPTOR sd = nullptr;
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorA(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) return nullptr;
  return sd;
}

std::string win_error(DWORD code) {
  char *msg = nullptr;
  DWORD n = FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                           nullptr, code, 0, reinterpret_cast<char *>(&msg), 0, nullptr);
  std::string s = n && msg ? std::string(msg, n) : "error " + std::to_string(code);
  if (msg) LocalFree(msg);
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == '.' || s.back() == ' ')) s.pop_back();
  return s;
}

constexpr DWORD kPipeMode = PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS;

HANDLE new_instance(Entry &e, bool first) {
  SECURITY_ATTRIBUTES sa{sizeof sa, e.sd, FALSE};
  DWORD open = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0);
  return CreateNamedPipeA(e.name.c_str(), open, kPipeMode, PIPE_UNLIMITED_INSTANCES, 65536, 65536, 0, &sa);
}

void accept_loop(std::shared_ptr<Entry> e, HANDLE inst) {
  HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  while (inst != INVALID_HANDLE_VALUE) {
    OVERLAPPED ov{};
    ov.hEvent = ev;
    ResetEvent(ev);
    BOOL ok = ConnectNamedPipe(inst, &ov);
    DWORD err = ok ? 0 : GetLastError();
    bool connected = ok || err == ERROR_PIPE_CONNECTED;
    if (!connected && err == ERROR_IO_PENDING) {
      HANDLE hs[2] = {ev, e->stop};
      if (WaitForMultipleObjects(2, hs, FALSE, INFINITE) != WAIT_OBJECT_0) {
        CancelIoEx(inst, &ov);
        DWORD n = 0;
        GetOverlappedResult(inst, &ov, &n, TRUE);
        CloseHandle(inst);
        break;
      }
      DWORD n = 0;
      connected = GetOverlappedResult(inst, &ov, &n, FALSE) != 0;
      err = connected ? 0 : GetLastError();
    }
    if (!connected) {
      if (err == ERROR_NO_DATA) {  // the client left before we saw it
        DisconnectNamedPipe(inst);
        continue;
      }
      CloseHandle(inst);
      break;
    }
    HANDLE next = new_instance(*e, false);
    std::lock_guard<std::mutex> lock(g_mu);
    e->waiting.push_back(inst);
    g_cv.notify_all();
    inst = next;
  }
  CloseHandle(ev);
  std::lock_guard<std::mutex> lock(g_mu);
  e->eof = true;
  e->done = true;
  g_cv.notify_all();
}

// Ends the worker thread of `e`: cancels its blocking call until it
// returns (at most about a second, then leaves it).
bool stop_worker(Entry &e) {
  if (!e.th.joinable()) return true;
  for (int i = 0; i < 200 && !e.done; i++) {
    if (e.stop) SetEvent(e.stop);
    if (e.h != INVALID_HANDLE_VALUE) {
      if (e.overlapped) CancelIoEx(e.h, nullptr);
      else if (HANDLE t = e.thread.load()) CancelSynchronousIo(t);
    }
    if (!e.done) Sleep(5);
  }
  if (!e.done) {
    e.th.detach();
    return false;  // the handle in e.thread stays open with the thread
  }
  e.th.join();
  if (HANDLE t = e.thread.exchange(nullptr)) CloseHandle(t);
  return true;
}

// ---- processes ----

struct Proc {
  HANDLE process = nullptr, job = nullptr;
};
std::map<Pid, Proc> g_procs;

// Command-line quoting understood by the Microsoft C runtime.
std::string quote(const std::string &a) {
  if (!a.empty() && a.find_first_of(" \t\n\v\"") == std::string::npos) return a;
  std::string out = "\"";
  size_t slashes = 0;
  for (char c : a) {
    if (c == '\\') {
      slashes++;
      continue;
    }
    if (c == '"') out.append(slashes * 2 + 1, '\\');
    else out.append(slashes, '\\');
    slashes = 0;
    out += c;
  }
  out.append(slashes * 2, '\\');
  return out + "\"";
}

// CreateProcess with only `inherit` inherited and stdio from `in`/`out`.
bool create(const std::string &app, const std::string &cmdline, const std::string &cwd, DWORD flags, HANDLE in,
            HANDLE out, std::vector<HANDLE> inherit, PROCESS_INFORMATION &pi) {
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
  si.StartupInfo.hStdError = out;
  si.lpAttributeList = list;
  std::string cl = cmdline;
  ok = ok && CreateProcessA(app.c_str(), cl.data(), nullptr, nullptr, TRUE, flags | EXTENDED_STARTUPINFO_PRESENT,
                            nullptr, cwd.empty() ? nullptr : cwd.c_str(), &si.StartupInfo, &pi) != 0;
  DeleteProcThreadAttributeList(list);
  return ok;
}

HANDLE open_null(SECURITY_ATTRIBUTES *sa) {
  return CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, sa, OPEN_EXISTING, 0, nullptr);
}

}  // namespace

long read(int h, char *buf, size_t n) {
  std::lock_guard<std::mutex> lock(g_mu);
  auto e = find(h);
  if (!e || e->listener) return 0;
  if (!e->buf.empty()) {
    size_t k = std::min(n, e->buf.size());
    std::memcpy(buf, e->buf.data(), k);
    e->buf.erase(0, k);
    return static_cast<long>(k);
  }
  return e->eof || !e->readable ? 0 : -1;
}

bool write_all(int h, std::string_view s) {
  std::shared_ptr<Entry> e;
  {
    std::lock_guard<std::mutex> lock(g_mu);
    e = find(h);
  }
  if (!e || e->listener) return false;
  size_t off = 0;
  while (off < s.size()) {
    DWORD chunk = static_cast<DWORD>(std::min<size_t>(s.size() - off, 1u << 20));
    DWORD n = 0;
    if (!e->overlapped) {
      if (!WriteFile(e->h, s.data() + off, chunk, &n, nullptr) || n == 0) return false;
    } else {
      OVERLAPPED ov{};
      ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
      BOOL ok = WriteFile(e->h, s.data() + off, chunk, nullptr, &ov);
      if (!ok && GetLastError() == ERROR_IO_PENDING) {
        if (WaitForSingleObject(ov.hEvent, 5000) != WAIT_OBJECT_0) CancelIoEx(e->h, &ov);
        ok = TRUE;
      }
      ok = ok && GetOverlappedResult(e->h, &ov, &n, TRUE);
      CloseHandle(ov.hEvent);
      if (!ok || n == 0) return false;
    }
    off += n;
  }
  return true;
}

void close(int h) {
  std::shared_ptr<Entry> e;
  {
    std::lock_guard<std::mutex> lock(g_mu);
    auto it = g_table.find(h);
    if (it == g_table.end()) return;
    e = it->second;
    g_table.erase(it);
  }
  bool stopped = stop_worker(*e);
  if (e->listener) {
    for (HANDLE w : e->waiting) CloseHandle(w);
    if (e->stop && stopped) CloseHandle(e->stop);
    if (e->sd && stopped) LocalFree(e->sd);
    return;
  }
  if (stopped && e->h != INVALID_HANDLE_VALUE) CloseHandle(e->h);
}

int poll(std::vector<PollItem> &items, int timeout_ms) {
  std::unique_lock<std::mutex> lock(g_mu);
  auto check = [&] {
    int n = 0;
    for (auto &i : items) {
      auto e = find(i.h);
      i.ready = e && (e->listener ? !e->waiting.empty() || e->eof : !e->buf.empty() || e->eof);
      n += i.ready ? 1 : 0;
    }
    return n;
  };
  int n = check();
  if (n || timeout_ms <= 0) return n;
  g_cv.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&] { return check() > 0; });
  return check();
}

std::string endpoint(const std::string &, const std::string &id) {
  return "\\\\.\\pipe\\tureen-" + user_sid() + "-" + id;
}

int listen(const std::string &name, std::string &error) {
  auto e = std::make_shared<Entry>();
  e->listener = true;
  e->name = name;
  e->sd = user_only("");
  if (!e->sd) {
    error = "cannot build the session pipe security descriptor";
    return -1;
  }
  // FIRST_PIPE_INSTANCE: fail if another process already owns this name.
  HANDLE first = new_instance(*e, true);
  if (first == INVALID_HANDLE_VALUE) {
    error = "cannot create the session pipe " + name + ": " + win_error(GetLastError());
    LocalFree(e->sd);
    return -1;
  }
  e->stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  int id = add(e);
  e->th = std::thread(accept_loop, e, first);
  return id;
}

int accept(int listener) {
  HANDLE h = INVALID_HANDLE_VALUE;
  {
    std::lock_guard<std::mutex> lock(g_mu);
    auto e = find(listener);
    if (!e || !e->listener || e->waiting.empty()) return -1;
    h = e->waiting.front();
    e->waiting.pop_front();
  }
  return add_stream(h, true, true);
}

int connect(const std::string &name, Pid server_pid, std::string &error) {
  if (name.rfind("\\\\.\\pipe\\tureen-", 0) != 0) {
    error = "not a session pipe";
    return -1;
  }
  int64_t deadline = now_ms() + 5000;
  HANDLE h = INVALID_HANDLE_VALUE;
  for (;;) {
    // Identification level: the server may learn who connects but cannot
    // act as this user.
    h = CreateFileA(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                    FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
    if (h != INVALID_HANDLE_VALUE) break;
    DWORD err = GetLastError();
    if (err == ERROR_PIPE_BUSY && now_ms() < deadline) {
      WaitNamedPipeA(name.c_str(), 1000);
      continue;
    }
    error = win_error(err);
    return -1;
  }
  ULONG pid = 0;
  if (server_pid > 0 && (!GetNamedPipeServerProcessId(h, &pid) || static_cast<Pid>(pid) != server_pid)) {
    CloseHandle(h);
    error = "the session pipe is served by another process";
    return -1;
  }
  return add_stream(h, true, true);
}

void remove_endpoint(const std::string &) {}  // a pipe goes away with its last handle

Pid spawn(const std::vector<std::string> &argv, const std::string &cwd,
          const std::vector<std::pair<std::string, std::string>> &env, bool group, int &out) {
  if (argv.empty()) return -1;
  SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
  HANDLE rd = nullptr, wr = nullptr;
  if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;
  SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
  HANDLE nul = open_null(&sa);
  std::string cmdline;
  for (const auto &a : argv) cmdline += (cmdline.empty() ? "" : " ") + quote(a);
  // The child inherits this process's environment block: set the extra
  // variables only around CreateProcess.
  std::vector<std::pair<std::string, std::optional<std::string>>> saved;
  for (const auto &e : env) {
    char buf[32768];
    DWORD n = GetEnvironmentVariableA(e.first.c_str(), buf, sizeof buf);
    saved.emplace_back(e.first, n && n < sizeof buf ? std::optional<std::string>(std::string(buf, n)) : std::nullopt);
    SetEnvironmentVariableA(e.first.c_str(), e.second.c_str());
  }
  PROCESS_INFORMATION pi{};
  DWORD flags = CREATE_NO_WINDOW | CREATE_SUSPENDED | (group ? CREATE_NEW_PROCESS_GROUP : 0);
  bool ok = nul != INVALID_HANDLE_VALUE && create(argv[0], cmdline, cwd, flags, nul, wr, {nul, wr}, pi);
  for (const auto &s : saved) SetEnvironmentVariableA(s.first.c_str(), s.second ? s.second->c_str() : nullptr);
  CloseHandle(wr);
  if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
  if (!ok) {
    CloseHandle(rd);
    return -1;
  }
  // A job ends the child and its descendants together, also when this
  // process dies.
  Proc p{pi.hProcess, CreateJobObjectW(nullptr, nullptr)};
  if (p.job) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(p.job, JobObjectExtendedLimitInformation, &li, sizeof li) ||
        !AssignProcessToJobObject(p.job, pi.hProcess)) {
      CloseHandle(p.job);
      p.job = nullptr;
    }
  }
  ResumeThread(pi.hThread);
  CloseHandle(pi.hThread);
  g_procs[pi.dwProcessId] = p;
  out = add_stream(rd, false, true);
  return pi.dwProcessId;
}

bool reap(Pid pid, int &code) {
  auto it = g_procs.find(pid);
  if (it == g_procs.end()) {
    code = -1;
    return true;
  }
  if (WaitForSingleObject(it->second.process, 0) != WAIT_OBJECT_0) return false;
  DWORD c = 0;
  GetExitCodeProcess(it->second.process, &c);
  code = static_cast<int>(c);
  CloseHandle(it->second.process);
  if (it->second.job) CloseHandle(it->second.job);  // ends what the child left behind
  g_procs.erase(it);
  return true;
}

// Windows has no SIGTERM for GUI and detached processes: callers ask the
// child to quit over its own channel first, then this ends it.
void terminate(Pid pid, bool, bool) {
  auto it = g_procs.find(pid);
  if (it == g_procs.end()) return;
  if (it->second.job) TerminateJobObject(it->second.job, 1);
  else TerminateProcess(it->second.process, 1);
}

bool alive(Pid pid) {
  if (pid <= 0 || pid > 0xffffffffll) return false;
  HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
  if (!h) return GetLastError() == ERROR_ACCESS_DENIED;
  bool running = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
  CloseHandle(h);
  return running;
}

Pid self() { return GetCurrentProcessId(); }

Pid parent() {
  DWORD me = GetCurrentProcessId();
  Pid out = 0;
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE) return 0;
  PROCESSENTRY32 pe{};
  pe.dwSize = sizeof pe;
  for (BOOL ok = Process32First(snap, &pe); ok; ok = Process32Next(snap, &pe))
    if (pe.th32ProcessID == me) {
      out = pe.th32ParentProcessID;
      break;
    }
  CloseHandle(snap);
  return out;
}

void sleep_ms(int ms) { Sleep(static_cast<DWORD>(ms)); }

namespace {
bool wsa_ready() {
  static const bool ok = [] {
    WSADATA d;
    return WSAStartup(MAKEWORD(2, 2), &d) == 0;
  }();
  return ok;
}
}  // namespace

int free_loopback_port() {
  if (!wsa_ready()) return 0;
  SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == INVALID_SOCKET) return 0;
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  int len = sizeof a;
  int port = 0;
  if (::bind(s, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0 &&
      ::getsockname(s, reinterpret_cast<sockaddr *>(&a), &len) == 0)
    port = ntohs(a.sin_port);
  ::closesocket(s);
  return port;
}

bool port_open(int port) {
  if (!wsa_ready()) return false;
  SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == INVALID_SOCKET) return false;
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  a.sin_port = htons(static_cast<uint16_t>(port));
  bool ok = ::connect(s, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0;
  ::closesocket(s);
  return ok;
}

std::vector<DirEntry> read_dir(const std::string &dir) {
  std::vector<DirEntry> out;
  WIN32_FIND_DATAA fd{};
  HANDLE f = FindFirstFileExA(join_path(dir, "*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
  if (f == INVALID_HANDLE_VALUE) return out;
  do {
    DirEntry x;
    x.name = fd.cFileName;
    if (x.name == "." || x.name == "..") continue;
    // Links and junctions are reparse points: never followed.
    bool link = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    x.is_dir = !link && (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    x.is_file = !link && !x.is_dir && (fd.dwFileAttributes & FILE_ATTRIBUTE_DEVICE) == 0;
    uint64_t t = (uint64_t(fd.ftLastWriteTime.dwHighDateTime) << 32) | fd.ftLastWriteTime.dwLowDateTime;
    x.mtime_ms = t >= 116444736000000000ull ? static_cast<int64_t>((t - 116444736000000000ull) / 10000) : 0;
    x.size = static_cast<int64_t>((uint64_t(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow);
    out.push_back(std::move(x));
  } while (FindNextFileA(f, &fd));
  FindClose(f);
  return out;
}

bool private_dir(const std::string &path, std::string &error) {
  PSECURITY_DESCRIPTOR sd = user_only("OICI");
  if (!sd) {
    error = "cannot build a security descriptor for " + path;
    return false;
  }
  SECURITY_ATTRIBUTES sa{sizeof sa, sd, FALSE};
  bool ok = CreateDirectoryA(path.c_str(), &sa) != 0;
  DWORD err = ok ? 0 : GetLastError();
  DWORD attrs = GetFileAttributesA(path.c_str());
  if (!ok && err != ERROR_ALREADY_EXISTS) {
    error = "cannot create " + path + ": " + win_error(err);
  } else if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY) ||
             (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
    error = path + " must be a directory, not a link";
    ok = false;
    err = 1;
  } else if (!ok) {
    // It existed: apply the same protected DACL again. Only its owner (or
    // an administrator) may change it.
    BOOL present = FALSE, defaulted = FALSE;
    PACL dacl = nullptr;
    GetSecurityDescriptorDacl(sd, &present, &dacl, &defaulted);
    std::string p = path;
    DWORD r = SetNamedSecurityInfoA(p.data(), SE_FILE_OBJECT,
                                    DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr,
                                    nullptr, dacl, nullptr);
    if (r != ERROR_SUCCESS) error = path + " must belong to this user: " + win_error(r);
    else err = 0;
    ok = r == ERROR_SUCCESS;
  }
  LocalFree(sd);
  return ok;
}

Detached detach(const std::vector<std::string> &args, const std::string &log_path, int timeout_ms) {
  Detached d;
  // The background run: the parent passed the write end of its pipe.
  if (const char *v = std::getenv("TUREEN_DEV_READY"); v && *v) {
    unsigned long long value = std::strtoull(v, nullptr, 10);
    _putenv_s("TUREEN_DEV_READY", "");
    HANDLE h = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(value));
    if (value && GetFileType(h) == FILE_TYPE_PIPE) d.ready = add_stream(h, false, false);
    return d;
  }
  d.parent = true;
  SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
  HANDLE rd = nullptr, wr = nullptr;
  if (!CreatePipe(&rd, &wr, &sa, 0)) {
    d.error = "pipe failed";
    return d;
  }
  SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
  HANDLE log = CreateFileA(log_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
  HANDLE nul = open_null(&sa);
  std::string self_path = self_exe();
  std::string cmdline = quote(self_path);
  for (const auto &a : args) cmdline += " " + quote(a);
  SetEnvironmentVariableA("TUREEN_DEV_READY", std::to_string(reinterpret_cast<uintptr_t>(wr)).c_str());
  PROCESS_INFORMATION pi{};
  bool ok = log != INVALID_HANDLE_VALUE && nul != INVALID_HANDLE_VALUE &&
            create(self_path, cmdline, {}, DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP, nul, log, {nul, log, wr}, pi);
  SetEnvironmentVariableA("TUREEN_DEV_READY", nullptr);
  CloseHandle(wr);
  if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
  if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
  if (!ok) {
    CloseHandle(rd);
    d.error = "cannot start the background session";
    return d;
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  int64_t deadline = now_ms() + timeout_ms;
  while (now_ms() < deadline) {
    DWORD avail = 0;
    if (!PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr)) break;  // the background run exited
    if (!avail) {
      Sleep(20);
      continue;
    }
    char c;
    DWORD n = 0;
    if (!ReadFile(rd, &c, 1, &n, nullptr) || n == 0 || c == '\n') break;
    d.line += c;
  }
  CloseHandle(rd);
  return d;
}

#endif

}  // namespace tureen::cli::dio
