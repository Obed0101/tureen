#include "session.h"
#include "session_decode.h"

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <filesystem>
#include <string_view>
#include <system_error>

#include "devio.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#include <stdlib.h>
#else
#include <fcntl.h>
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

std::string random_hex(size_t bytes) {
  std::string raw(bytes, '\0');
  size_t got = 0;
#if defined(_WIN32)
  if (BCryptGenRandom(nullptr, reinterpret_cast<unsigned char *>(raw.data()), static_cast<ULONG>(bytes),
                      BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0)
    got = bytes;
#else
  int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
  while (fd >= 0 && got < bytes) {
    ssize_t n = ::read(fd, &raw[got], bytes - got);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    got += static_cast<size_t>(n);
  }
  if (fd >= 0) ::close(fd);
#endif
  if (got < bytes) std::abort();  // no randomness: never fall back to a guessable value
  constexpr std::string_view hex = "0123456789abcdef";
  std::string out;
  for (unsigned char c : raw) {
    out += hex[c >> 4];
    out += hex[c & 15];
  }
  return out;
}

std::optional<std::string> session_dir(Error &err) {
  std::string base;
#if defined(_WIN32)
  // %LOCALAPPDATA%\tureen\sessions, with a DACL that grants only this user.
  const char *local = std::getenv("LOCALAPPDATA");
  if (!local || !*local || !is_dir(local)) {
    err = {"E_SESSION_DIR", "LOCALAPPDATA is not set", "", kEnvironment};
    return std::nullopt;
  }
  std::string parent = join_path(local, "tureen");
  std::error_code ec;
  if (!is_dir(parent) && !std::filesystem::create_directory(parent, ec) && !is_dir(parent)) {
    err = {"E_SESSION_DIR", "cannot create " + parent, "", kEnvironment};
    return std::nullopt;
  }
  base = join_path(parent, "sessions");
#else
  const char *xdg = std::getenv("XDG_RUNTIME_DIR");
  if (xdg && *xdg == '/' && is_dir(xdg)) {
    base = join_path(xdg, "tureen");
  } else {
    const char *tmp = std::getenv("TMPDIR");
    base = join_path(tmp && *tmp == '/' ? tmp : "/tmp", "tureen-" + std::to_string(::getuid()));
  }
#endif
  std::string why;
  if (!dio::private_dir(base, why)) {
    err = {"E_SESSION_DIR", why, "remove it and run the command again", kEnvironment};
    return std::nullopt;
  }
  return base;
}

void start_lock_client(const std::string &kind) {
  auto id = kind + "-" + random_hex(12);
  auto label = id.substr(0, kind.size() + 9);
#if defined(_WIN32)
  _putenv_s("TUREEN_LOCK_OWNER", id.c_str());
  _putenv_s("TUREEN_LOCK_LABEL", label.c_str());
#else
  ::setenv("TUREEN_LOCK_OWNER", id.c_str(), 1);
  ::setenv("TUREEN_LOCK_LABEL", label.c_str(), 1);
#endif
}

namespace {

std::optional<SessionInfo> read_info(const std::string &path) {
  auto text = read_file(path, 1u << 16);
  return text ? parse_session_info(*text) : std::nullopt;
}

}  // namespace

std::vector<SessionInfo> list_sessions() {
  std::vector<SessionInfo> out;
  Error err;
  auto dir = session_dir(err);
  if (!dir) return out;
  for (const auto &e : dio::read_dir(*dir)) {
    const std::string &name = e.name;
    if (!e.is_file || name.size() < 7 || name.compare(0, 2, "s_") != 0 ||
        name.compare(name.size() - 5, 5, ".json") != 0)
      continue;
    std::string path = join_path(*dir, name);
    auto s = read_info(path);
    if (!s || name != s->id + ".json" || s->socket != dio::endpoint(*dir, s->id)) continue;
    if (!dio::alive(s->pid)) {
      std::remove(path.c_str());
      dio::remove_endpoint(s->socket);
      continue;
    }
    out.push_back(*s);
  }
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
    if (same_path(s.project, *project)) mine.push_back(s);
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
  std::string why;
  int h = dio::connect(s.socket, s.pid, why);
  if (h < 0) {
    err = {"E_SESSION_UNAVAILABLE", "cannot reach session " + s.id + ": " + why, "", kUnavailable};
    return std::nullopt;
  }
  json::Value req = json::Value::object();
  req.set("id", json::Value::number(1));
  req.set("op", json::Value::string(op));
  std::string fallback = "cli-" + std::to_string(dio::parent());
  const char *owner = std::getenv("TUREEN_LOCK_OWNER");
  req.set("client", json::Value::string(owner && *owner ? owner : fallback));
  const char *label = std::getenv("TUREEN_LOCK_LABEL");
  req.set("label", json::Value::string(label && *label ? label : fallback));
  req.set("args", args.is_object() ? args : json::Value::object());
  if (!dio::write_all(h, json::write(req) + "\n")) {  // SIGPIPE is ignored in main
    dio::close(h);
    err = {"E_SESSION_UNAVAILABLE", "session closed the connection", "", kUnavailable};
    return std::nullopt;
  }
  std::string buf;
  int64_t deadline = now_ms() + timeout_ms;
  std::array<char, 65536> chunk{};
  while (buf.find('\n') == std::string::npos) {
    int64_t left = deadline - now_ms();
    if (left <= 0) {
      dio::close(h);
      err = {"E_TIMEOUT", op + " did not answer within " + std::to_string(timeout_ms / 1000) + " s", "", kFailure};
      return std::nullopt;
    }
    std::vector<dio::PollItem> items{{h}};
    if (dio::poll(items, static_cast<int>(left)) <= 0) continue;
    long n = dio::read(h, chunk.data(), chunk.size());
    if (n < 0) continue;
    if (n == 0) break;
    buf.append(chunk.data(), static_cast<size_t>(n));
    if (buf.size() > (64u << 20)) break;
  }
  dio::close(h);
  return parse_session_reply(buf, err);
}

}  // namespace tureen::cli
