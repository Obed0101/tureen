#include "session.h"
#include "session_decode.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if !defined(_WIN32)
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace tureen::cli {

json::Value session_json(const SessionInfo &s) {
  json::Value v = json::Value::object();
  v.set("session", json::Value::string(s.id));
  if (s.id.rfind("s_",0) == 0) v.set("app",json::Value::string("app_" + s.id.substr(2)));
  v.set("project", json::Value::string(s.project));
  v.set("url", json::Value::string(s.url));
  v.set("mode", json::Value::string(s.mode));
  v.set("pid", json::Value::number(s.pid));
  v.set("startedMs", json::Value::number(s.started_ms));
  return v;
}

#if defined(_WIN32)

std::optional<std::string> session_dir(Error &err) {
  err = {"E_UNSUPPORTED", "dev sessions are not implemented on Windows yet", "", kEnvironment};
  return std::nullopt;
}
std::vector<SessionInfo> list_sessions() { return {}; }
std::optional<SessionInfo> pick_session(const Args &, Error &err) { return session_dir(err), std::nullopt; }
std::optional<SessionInfo> find_session(const std::string &, Error &err) { return session_dir(err), std::nullopt; }
std::string random_hex(size_t) { return {}; }
void start_lock_client(const std::string &) {}
std::optional<json::Value> session_call(const SessionInfo &, const std::string &, const json::Value &, Error &err,
                                        int) {
  session_dir(err);
  return std::nullopt;
}

#else

std::string random_hex(size_t bytes) {
  std::string raw(bytes, '\0');
  int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
  size_t got = 0;
  while (fd >= 0 && got < bytes) {
    ssize_t n = ::read(fd, &raw[got], bytes - got);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    got += static_cast<size_t>(n);
  }
  if (fd >= 0) ::close(fd);
  if (got < bytes) std::abort();  // no randomness: never fall back to a guessable value
  static const char *hex = "0123456789abcdef";
  std::string out;
  for (unsigned char c : raw) {
    out += hex[c >> 4];
    out += hex[c & 15];
  }
  return out;
}

std::optional<std::string> session_dir(Error &err) {
  std::string base;
  const char *xdg = std::getenv("XDG_RUNTIME_DIR");
  if (xdg && xdg[0] == '/' && is_dir(xdg)) {
    base = join_path(xdg, "tureen");
  } else {
    const char *tmp = std::getenv("TMPDIR");
    base = join_path(tmp && tmp[0] == '/' ? tmp : "/tmp", "tureen-" + std::to_string(::getuid()));
  }
  if (::mkdir(base.c_str(), 0700) != 0 && errno != EEXIST) {
    err = {"E_SESSION_DIR", "cannot create " + base + ": " + std::strerror(errno), "", kEnvironment};
    return std::nullopt;
  }
  struct stat st {};
  if (::lstat(base.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::getuid() ||
      (st.st_mode & 0077) != 0) {
    err = {"E_SESSION_DIR", base + " must be a directory owned by this user with mode 0700",
           "remove it and run the command again", kEnvironment};
    return std::nullopt;
  }
  return base;
}

void start_lock_client(const std::string &kind) {
  auto id = kind + "-" + random_hex(12);
  ::setenv("TUREEN_LOCK_OWNER",id.c_str(),1);
  ::setenv("TUREEN_LOCK_LABEL",id.substr(0,kind.size()+9).c_str(),1);
}

namespace {

std::optional<SessionInfo> read_info(const std::string &path) {
  auto text = read_file(path, 1u << 16);
  return text ? parse_session_info(*text) : std::nullopt;
}

bool alive(int64_t pid) { return ::kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM; }

}  // namespace

std::vector<SessionInfo> list_sessions() {
  std::vector<SessionInfo> out;
  Error err;
  auto dir = session_dir(err);
  if (!dir) return out;
  DIR *d = ::opendir(dir->c_str());
  if (!d) return out;
  while (dirent *e = ::readdir(d)) {
    std::string name = e->d_name;
    if (name.size() < 7 || name.compare(0, 2, "s_") != 0 || name.compare(name.size() - 5, 5, ".json") != 0) continue;
    std::string path = join_path(*dir, name);
    auto s = read_info(path);
    if (!s || name != s->id + ".json" || s->socket != join_path(*dir, s->id + ".sock")) continue;
    if (!alive(s->pid)) {
      ::unlink(path.c_str());
      ::unlink(s->socket.c_str());
      continue;
    }
    out.push_back(*s);
  }
  ::closedir(d);
  return out;
}

std::optional<SessionInfo> find_session(const std::string &id, Error &err) {
  for (auto &s : list_sessions())
    if (s.id == id) return s;
  err = {"E_SESSION_NOT_FOUND", "no running session " + id, "run `tureen session list`", kUnavailable};
  return std::nullopt;
}

std::optional<SessionInfo> pick_session(const Args &a, Error &err) {
  if (auto id = a.get("--session")) return find_session(*id, err);
  auto project = project_from(a, err);
  if (!project) return std::nullopt;
  std::vector<SessionInfo> mine;
  for (auto &s : list_sessions())
    if (s.project == *project) mine.push_back(s);
  if (mine.size() == 1) return mine[0];
  if (mine.empty()) {
    err = {"E_SESSION_NOT_FOUND", "no dev session for " + *project, "start one with `tureen dev --detach`",
           kUnavailable};
  } else {
    err = {"E_SESSION_AMBIGUOUS", std::to_string(mine.size()) + " dev sessions for " + *project,
           "pass --session <id> (see `tureen session list`)", kUsage};
  }
  return std::nullopt;
}

std::optional<json::Value> session_call(const SessionInfo &s, const std::string &op, const json::Value &args,
                                        Error &err, int timeout_ms) {
  int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd >= 0) ::fcntl(fd, F_SETFD, FD_CLOEXEC);
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  if (fd < 0 || s.socket.size() >= sizeof addr.sun_path) {
    if (fd >= 0) ::close(fd);
    err = {"E_SESSION_UNAVAILABLE", "bad session socket", "", kUnavailable};
    return std::nullopt;
  }
  std::memcpy(addr.sun_path, s.socket.c_str(), s.socket.size() + 1);
  if (::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) != 0) {
    ::close(fd);
    err = {"E_SESSION_UNAVAILABLE", "cannot reach session " + s.id + ": " + std::strerror(errno), "", kUnavailable};
    return std::nullopt;
  }
  json::Value req = json::Value::object();
  req.set("id", json::Value::number(1));
  req.set("op", json::Value::string(op));
  const char *owner = std::getenv("TUREEN_LOCK_OWNER");
  req.set("client", json::Value::string(owner && *owner ? owner : "cli-" + std::to_string(::getppid())));
  const char *label = std::getenv("TUREEN_LOCK_LABEL");
  req.set("label", json::Value::string(label && *label ? label : "cli-" + std::to_string(::getppid())));
  req.set("args", args.is_object() ? args : json::Value::object());
  std::string line = json::write(req) + "\n";
  size_t off = 0;
  while (off < line.size()) {
    ssize_t n = ::write(fd, line.data() + off, line.size() - off);  // SIGPIPE is ignored in main
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) {
      ::close(fd);
      err = {"E_SESSION_UNAVAILABLE", "session closed the connection", "", kUnavailable};
      return std::nullopt;
    }
    off += static_cast<size_t>(n);
  }
  std::string buf;
  int64_t deadline = now_ms() + timeout_ms;
  char chunk[65536];
  while (buf.find('\n') == std::string::npos) {
    int64_t left = deadline - now_ms();
    if (left <= 0) {
      ::close(fd);
      err = {"E_TIMEOUT", op + " did not answer within " + std::to_string(timeout_ms / 1000) + " s", "", kFailure};
      return std::nullopt;
    }
    pollfd p{fd, POLLIN, 0};
    int r = ::poll(&p, 1, static_cast<int>(left));
    if (r < 0 && errno == EINTR) continue;
    if (r <= 0) continue;
    ssize_t n = ::read(fd, chunk, sizeof chunk);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    buf.append(chunk, static_cast<size_t>(n));
    if (buf.size() > (64u << 20)) break;
  }
  ::close(fd);
  return parse_session_reply(buf, err);
}

#endif

}  // namespace tureen::cli
