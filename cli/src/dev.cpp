// `tureen dev`: the session host (daemon) of the local development loop
// (specs/devloop/LIVE_RELOAD.md, specs/product/DEVELOPER_EXPERIENCE.md).
//
// One process per session. It owns:
//   - the session socket (Unix socket in a 0700 directory) that the runtime
//     and the other CLI commands connect to,
//   - the dev server (Vite on 127.0.0.1) when the project uses one,
//   - the dev runtime process (tureen-dev-runtime),
//   - the file watcher that classifies changes into update levels 1-3,
//   - the log and update history that `tureen logs` and agents query.
// Only the optional inspector and Vite listen on TCP, both on loopback.
#include "dev.h"

#include "commands.h"
#include "inspector.h"
#include "device_lock.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <set>

#include "manifest.h"
#include "session.h"
#include "ui.h"

#if !defined(_WIN32)
#include "console_location.h"
#include <arpa/inet.h>
#include "dev_modules.h"
#include <dirent.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace tureen::cli {

#if defined(_WIN32)

int dev_main(const std::vector<std::string> &args) {
  bool json_out = false;
  for (const auto &a : args) json_out = json_out || a == "--json";
  return report({"E_UNSUPPORTED", "tureen dev is not implemented on Windows yet", "", kEnvironment}, json_out);
}

#else

namespace {

using json::Value;

volatile sig_atomic_t g_stop = 0;
void on_signal(int) { g_stop = 1; }

void set_cloexec(int fd) { ::fcntl(fd, F_SETFD, FD_CLOEXEC); }
void set_nonblock(int fd) { ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK); }

bool write_all(int fd, const std::string &s) {
  size_t off = 0;
  while (off < s.size()) {
    ssize_t n = ::write(fd, s.data() + off, s.size() - off);
    if (n < 0 && errno == EINTR) continue;
    if (n < 0 && errno == EAGAIN) {
      pollfd p{fd, POLLOUT, 0};
      if (::poll(&p, 1, 5000) <= 0) return false;
      continue;
    }
    if (n <= 0) return false;
    off += static_cast<size_t>(n);
  }
  return true;
}

int free_loopback_port() {
  int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return 0;
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  a.sin_port = 0;
  socklen_t len = sizeof a;
  int port = 0;
  if (::bind(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0 &&
      ::getsockname(fd, reinterpret_cast<sockaddr *>(&a), &len) == 0)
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
  bool ok = ::connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0;
  ::close(fd);
  return ok;
}

// fork + exec with stdout and stderr into a pipe. With `group`, the child
// leads a new session so the whole tree can be signalled (npm, node).
pid_t spawn(const std::vector<std::string> &argv, const std::string &cwd,
            const std::vector<std::pair<std::string, std::string>> &env, bool group, int &out_fd) {
  int p[2];
  if (::pipe(p) != 0) return -1;
  set_cloexec(p[0]);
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
    std::vector<char *> av;
    for (const auto &s : argv) av.push_back(const_cast<char *>(s.c_str()));
    av.push_back(nullptr);
    ::execv(av[0], av.data());
    ::_exit(127);
  }
  ::close(p[1]);
  set_nonblock(p[0]);
  out_fd = p[0];
  return pid;
}

// A dev server URL path ("/src/style.css?t=1") as a project-relative path.
std::string project_path(std::string p) {
  size_t q = p.find_first_of("?#");
  if (q != std::string::npos) p.resize(q);
  while (!p.empty() && p[0] == '/') p.erase(0, 1);
  return p;
}

std::string ext_of(const std::string &path) {
  size_t dot = path.find_last_of('.');
  size_t slash = path.find_last_of('/');
  if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return {};
  return path.substr(dot);
}

// Console payloads are free-form and can contain serialized headers. Drop
// the whole field rather than trying to infer where a secret value ends.
std::string scrub(const std::string &text) {
  std::string lower = text;
  for (char &c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  for (const char *s : {"authorization", "cookie", "password", "bearer ", "access_token", "api_key",
                        "ghp_", "github_pat_", "sk-", "xoxb-", "eyjh"})
    if (lower.find(s) != std::string::npos) return "[redacted]";
  return text;
}

std::string clipped(std::string_view text, size_t bytes) {
  size_t n = std::min(text.size(), bytes);
  while (n && n < text.size() && (static_cast<unsigned char>(text[n]) & 0xc0) == 0x80) --n;
  return std::string(text.substr(0, n));
}

Value inspect_fields(const Value &v) {
  if (v.is_string()) return Value::string(scrub(v.text()));
  if (v.is_array()) {
    auto out = Value::array();
    for (const auto &item : v.items()) out.push(inspect_fields(item));
    return out;
  }
  if (v.is_object()) {
    auto out = Value::object();
    for (const auto &item : v.fields()) out.set(item.first, inspect_fields(item.second));
    return out;
  }
  return v;
}

struct FileState {
  int64_t mtime_ms = 0;
  int64_t size = 0;
};

struct LogEntry {
  uint64_t seq = 0;
  std::string ts, level, source, text, window, original;
  size_t bytes() const { return ts.size() + level.size() + source.size() + text.size() + window.size() + original.size(); }
};

struct Conn {
  uint64_t id = 0;
  int fd = -1;
  std::string in;
  bool runtime = false;
};

struct Pending {
  int64_t deadline = 0;
  std::function<void(bool ok, const Value &v)> done;
  bool page = false;    // answered by the page: lost if it navigates
  std::string window;   // target label, empty for the first window
  int64_t sent_ms = 0;
};

// A page event that may arrive before the file watcher sees the change
// (Vite watches with inotify; the host polls every 50 ms).
struct PageEvent {
  int64_t at = 0;
  bool hmr = false;  // false: a page load
  std::string path;  // HMR: project-relative path
};

// A file change waiting for the page to apply it.
struct Change {
  std::vector<std::string> files;
  int64_t write_ms = 0, detect_ms = 0, deadline = 0;
  int level = 0;  // expected level, 0 while unknown (dev server decides)
};

class Host {
 public:
  // configuration
  bool json_out = false, verbose = false;
  std::string project, mode, dev_url, root_rel;
  Manifest manifest;
  SessionInfo info;
  std::string token, info_path;
  int ready_fd = -1;  // --detach: the parent waits on this pipe
  int test_lifetime_fd = -1;  // EOF when an owning test runner exits

  int listen_fd = -1;
#ifdef TUREEN_INSPECTOR
  Inspector inspector;
#endif
  pid_t runtime_pid = -1, vite_pid = -1;
  int runtime_out = -1, vite_out = -1;
  std::string runtime_buf, vite_buf;
  std::map<int, Conn> conns;  // by fd
  uint64_t next_conn = 1;
  uint64_t runtime_conn = 0;
  std::map<uint64_t, Pending> pending;
  uint64_t next_rid = 1;
  std::deque<LogEntry> logs;
  size_t log_bytes = 0;
  DeviceLock lock;
  DevModules modules;
  std::deque<Value> audit;
  std::deque<Value> events;
  int64_t next_event = 1;
  int64_t next_audit = 1;
  uint64_t next_log = 1;
  std::map<std::string, std::string> locations;
  std::deque<Value> updates;
  uint64_t next_update = 1;
  std::map<std::string, FileState> files;
  bool files_truncated = false;
  std::optional<Change> change;
  std::deque<PageEvent> early;  // dev server modes: recent HMR and page loads
  std::set<std::string> windows;  // labels that reported ready
  int exit_code = 0;
  bool stopping = false;
  std::string stop_reason;
  ui::DevStatus status;  // live status view (terminal only)

  // ---- output ----
  void emit(Value v) {
    Value out = Value::object();
    const Value *t = v.get("type");
    out.set("type", t ? *t : Value::string("event"));
    out.set("ts", Value::string(iso_now()));
    for (const auto &f : v.fields())
      if (f.first != "type") out.set(f.first, f.second);
    out.set("eventSeq", Value::number(next_event++));
    events.push_back(out);
    if (events.size() > 512) events.pop_front();
    if (!json_out) return;
    std::printf("%s\n", json::write(out).c_str());
    std::fflush(stdout);
  }
  void human(const std::string &line) {
    if (!json_out) status.print(line);
  }
  void refresh_status() {
    if (!status.on()) return;
    status.windows.assign(windows.begin(), windows.end());
    status.clients = 0;
    for (const auto &c : conns)
      if (!c.second.runtime) status.clients++;
    status.tick();
  }

  void log(const std::string &level, const std::string &source, const std::string &text,
           const std::string &window = {}) {
    LogEntry e;
    e.seq = next_log++;
    e.ts = iso_now();
    e.level = clipped(level, 32);
    e.source = clipped(scrub(source.substr(0, source.find_first_of("?#"))), 2048);
    if (source.rfind("console ", 0) == 0 && source.size() <= 2048) {
      auto it = locations.find(source);
      if (it != locations.end()) e.original = it->second;
      else if (locations.size() < 256) {
        e.original = scrub(console_location(join_path(project, root_rel), info.url, std::string_view(source).substr(8)));
        locations.emplace(source, e.original);
      }
    }
    e.text = clipped(scrub(text), 8192);
    e.window = window;
    logs.push_back(e);
    log_bytes += e.bytes();
    while (logs.size() > 10000 || log_bytes > (50u << 20)) {
      log_bytes -= logs.front().bytes();
      logs.pop_front();
    }
    bool console = source != "runtime" && source != "vite" && source != "tureen";
    if (console || level == "error") {
      Value v = Value::object();
      v.set("type", Value::string("console"));
      v.set("seq", Value::number(static_cast<int64_t>(e.seq)));
      v.set("level", Value::string(level));
      v.set("source", Value::string(e.source));
      if (!window.empty()) v.set("window", Value::string(window));
      v.set("message", Value::string(e.text));
      emit(std::move(v));
    }
    if (level == "error") status.errors++;
    if (level == "warn" || level == "warning") status.warnings++;
    if (!json_out && (verbose || level == "error" || level == "warn")) {
      ui::Style style = level == "error" ? ui::Style::Red : level == "warn" ? ui::Style::Yellow : ui::Style::Dim;
      status.print(ui::paint(stderr, style, "[" + level + "]") + " " + e.text +
                   (e.source.empty() ? "" : "  (" + e.source + ")"));
    }
  }

  void record_update(int level, const std::string &reason, const std::vector<std::string> &files_changed,
                     int64_t write_ms, int64_t detect_ms, int64_t applied_ms, bool ok, const std::string &error = {}) {
    Value u = Value::object();
    u.set("type", Value::string("update"));
    u.set("seq", Value::number(static_cast<int64_t>(next_update++)));
    u.set("level", Value::number(level));
    u.set("reason", Value::string(reason));
    Value fl = Value::array();
    for (const auto &f : files_changed) fl.push(Value::string(f));
    u.set("files", std::move(fl));
    u.set("ok", Value::boolean(ok));
    if (!error.empty()) u.set("error", Value::string(error));
    // ms: from the file's modification time to the page reporting the
    // update as applied; detectMs: from the modification to detection.
    u.set("ms", Value::number(applied_ms - write_ms));
    u.set("detectMs", Value::number(detect_ms - write_ms));
    Value dev = Value::object();
    Value local = Value::object();
    local.set("ms", Value::number(applied_ms - write_ms));
    dev.set("local", std::move(local));
    u.set("devices", std::move(dev));
    updates.push_back(u);
    while (updates.size() > 1000) updates.pop_front();
    emit(u);
    std::string names;
    for (const auto &f : files_changed) names += (names.empty() ? "" : ", ") + f;
    if (ok) {
      status.reloads++;
      status.last_update = "level " + std::to_string(level) + " " + reason + " in " +
                           std::to_string(applied_ms - write_ms) + " ms";
    } else {
      status.failed++;
    }
    if (ok)
      human("update level " + std::to_string(level) + " (" + reason + ") in " +
            std::to_string(applied_ms - write_ms) + " ms: " + names);
    else
      human("update level " + std::to_string(level) + " failed: " + error);
  }

  // ---- runtime requests ----
  void runtime_request(const std::string &op, Value args, int timeout_ms,
                       std::function<void(bool, const Value &)> done, bool page = false) {
    auto it = conns.end();
    for (auto c = conns.begin(); c != conns.end(); ++c)
      if (c->second.id == runtime_conn) it = c;
    if (it == conns.end()) {
      Value e = Value::object();
      e.set("code", Value::string("E_RUNTIME_GONE"));
      e.set("message", Value::string("the dev runtime is not connected"));
      done(false, e);
      return;
    }
    uint64_t rid = next_rid++;
    Value req = Value::object();
    req.set("id", Value::number(static_cast<int64_t>(rid)));
    req.set("op", Value::string(op));
    std::string target;
    if (const Value *w = args.get("window"); w && w->is_string()) target = w->text();
    req.set("args", std::move(args));
    pending[rid] = Pending{now_ms() + timeout_ms, std::move(done), page, target, now_ms()};
    if (!write_all(it->second.fd, json::write(req) + "\n")) {
      auto p = std::move(pending[rid]);
      pending.erase(rid);
      Value e = Value::object();
      e.set("code", Value::string("E_RUNTIME_GONE"));
      e.set("message", Value::string("cannot write to the dev runtime"));
      p.done(false, e);
    }
  }

  void page_request(const std::string &window, const std::string &op, Value args, int timeout_ms,
                    std::function<void(bool, const Value &)> done) {
    Value a = Value::object();
    if (!window.empty()) a.set("window", Value::string(window));
    a.set("op", Value::string(op));
    a.set("args", std::move(args));
    runtime_request("page", std::move(a), timeout_ms, std::move(done), true);
  }

  // A new document cannot answer requests sent to the one it replaced.
  void fail_page_requests(const std::string &window, int64_t before_ms, const char *why) {
    std::string first = manifest.windows.empty() ? "" : manifest.windows.front().label;
    for (auto it = pending.begin(); it != pending.end();) {
      const Pending &p = it->second;
      bool match = p.page && p.sent_ms <= before_ms &&
                   (window.empty() || p.window == window || (p.window.empty() && window == first));
      if (!match) {
        ++it;
        continue;
      }
      auto done = std::move(it->second.done);
      it = pending.erase(it);
      done(false, error_value("E_NAVIGATED", why));
    }
  }

  // ---- client requests ----
  void reply_client(uint64_t conn_id, const Value &cid, bool ok, const Value &v) {
    for (auto &c : conns) {
      if (c.second.id != conn_id) continue;
      Value r = Value::object();
      r.set("id", cid);
      r.set("ok", Value::boolean(ok));
      r.set(ok ? "value" : "error", v);
      write_all(c.second.fd, json::write(r) + "\n");
      return;
    }
  }

  static Value error_value(const char *code, const std::string &msg) {
    Value e = Value::object();
    e.set("code", Value::string(code));
    e.set("message", Value::string(msg));
    return e;
  }

  static std::string str_arg(const Value &args, const char *k) {
    const Value *v = args.get(k);
    return v && v->is_string() ? v->text() : std::string();
  }

  Value logs_since(uint64_t since, const std::string &level, const std::string &source, size_t limit,
                   const std::string &window = {}) {
    auto rank = [](const std::string &l) {
      return l == "error" ? 4 : l == "warn" ? 3 : l == "info" || l == "log" ? 2 : 1;
    };
    int min = level.empty() ? 0 : rank(level);
    Value list = Value::array();
    size_t n = 0;
    uint64_t cursor = next_log;
    uint64_t first = logs.empty() ? next_log : logs.front().seq;
    for (const auto &e : logs) {
      if (e.seq < since) continue;
      if (!window.empty() && window != e.window) continue;
      if (rank(e.level) < min) continue;
      if (!source.empty() && e.source.rfind(source, 0) != 0 && !(source == "console" && e.source != "runtime" &&
                                                                 e.source != "vite" && e.source != "tureen"))
        continue;
      if (n++ >= limit) { cursor = e.seq; break; }
      Value v = Value::object();
      v.set("seq", Value::number(static_cast<int64_t>(e.seq)));
      v.set("ts", Value::string(e.ts));
      if (!e.original.empty()) v.set("original", Value::string(e.original));
      v.set("level", Value::string(e.level));
      v.set("source", Value::string(e.source));
      if (!e.window.empty()) v.set("window", Value::string(e.window));
      v.set("message", Value::string(e.text));
      list.push(std::move(v));
    }
    Value out = Value::object();
    out.set("entries", std::move(list));
    out.set("cursor", Value::number(static_cast<int64_t>(cursor)));
    uint64_t requested = std::max<uint64_t>(since, 1);
    out.set("dropped", Value::number(static_cast<int64_t>(requested < first ? first - requested : 0)));
    return out;
  }

  // The only entry point reachable from HTTP. Never dispatch a browser-supplied
  // operation to the generic session or page command handler.
  void inspect(const Value &args, InspectReply done) {
    auto answer = [done = std::move(done)](bool ok, const Value &v) { done(ok, inspect_fields(v)); };
    std::string panel = str_arg(args, "panel"), window = str_arg(args, "window");
    auto since = args.get("since") ? args.get("since")->as_int().value_or(-1) : 0;
    auto limit = args.get("limit") ? args.get("limit")->as_int().value_or(-1) : 100;
    if (since < 0 || limit < 1 || limit > 200)
      return answer(false, error_value("E_INVALID_ARGUMENT", "since must be non-negative; limit must be 1-200"));
    if (panel == "ipc" || panel == "permissions" || panel == "events")
      return runtime_request(panel, args, 5000, answer);
    if (panel == "elements" || panel == "storage" || panel == "performance")
      return page_request(window, panel, Value::object(), 5000, answer);
    if (panel == "sessions")
      return runtime_request("windows", Value::object(), 5000, [this, answer](bool ok, const Value &v) {
        if (!ok) return answer(false, v);
        Value out = v;
        out.set("session", Value::string(info.id));
        out.set("device", Value::string("local"));
        out.set("app", Value::string(manifest.app.id));
        out.set("connected", Value::boolean(runtime_conn != 0));
        answer(true, out);
      });
    if (panel == "console") return answer(true, logs_since(since, str_arg(args, "level"), "", limit, window));
    if (panel == "updates") {
      Value out = Value::object(), entries = Value::array();
      int64_t cursor = next_update;
      for (const auto &u : updates) {
        auto seq = *u.get("seq")->as_int();
        if (seq < since) continue;
        if (entries.items().size() == static_cast<size_t>(limit)) { cursor = seq; break; }
        entries.push(u);
      }
      auto first = static_cast<int64_t>(next_update - updates.size());
      out.set("entries", std::move(entries));
      out.set("cursor", Value::number(cursor));
      out.set("dropped", Value::number(std::max<int64_t>(0, first - std::max<int64_t>(1, since))));
      return answer(true, out);
    }
    answer(false, error_value("E_UNSUPPORTED", "unknown inspector panel"));
  }

  void handle_client(Conn &c, const Value &msg) {
    uint64_t conn_id = c.id;
    Value cid = msg.get("id") ? *msg.get("id") : Value();
    std::string op = str_arg(msg, "op");
    static const Value kEmpty = Value::object();
    const Value &args = msg.get("args") && msg.get("args")->is_object() ? *msg.get("args") : kEmpty;
    auto answer = [this, conn_id, cid](bool ok, const Value &v) { reply_client(conn_id, cid, ok, v); };
    std::string window = str_arg(args, "window");

    if (op == "inspector.query") return inspect(args, answer);
#ifdef TUREEN_INSPECTOR
    if (op == "inspector.open") {
      auto url = inspector.open([this](const Value &a, InspectReply done) { inspect(a, std::move(done)); });
      if (url.empty()) return answer(false, error_value("E_UNAVAILABLE", "cannot open local inspector or find its assets"));
      auto v = Value::object();
      v.set("url", Value::string(url));
      return answer(true, v);
    }
#endif
    if (op == "session.lock" || op == "session.unlock" || op == "ui.act" || op == "dev.call" ||
        op == "dev.eval" || op == "dev.reload" || op == "session.stop" || op == "dev.edit" ||
        op == "state.restore" || op == "state.checkpoint") {
      auto client = str_arg(msg, "client"), label = str_arg(msg, "label");
      if (client.empty() || client.size() > 128 || label.size() > 80)
        return answer(false, error_value("E_INVALID_ARGUMENT", "invalid lock client or label"));
      bool granted = lock.claim(client, label, op == "session.unlock");
      Value entry = Value::object();
      entry.set("seq", Value::number(next_audit++));
      entry.set("operation", Value::string(op));
      entry.set("granted", Value::boolean(granted));
      audit.push_back(std::move(entry));
      if (audit.size() > 512) audit.pop_front();
      if (!granted) return answer(false, error_value("E_DEVICE_LOCKED", "session held by " + lock.label));
    }
    if (op == "session.lock" || op == "session.unlock") {
      Value v = Value::object();
      v.set("locked", Value::boolean(!lock.owner.empty()));
      v.set("holder", Value::string(lock.label));
      answer(true, v);
    } else if (op == "state.restore" || op == "state.list" || op == "state.checkpoint" || op == "dev.edit") {
      Error error;
      auto v = modules.run(op, project, root_rel, args, error);
      answer(error.code.empty(), error.code.empty() ? v : error_value(error.code.c_str(), error.message));
    } else if (op == "audit.query" || op == "session.events") {
      const bool is_audit = op == "audit.query";
      const auto &stream = is_audit ? audit : events;
      auto next = is_audit ? next_audit : next_event;
      int64_t since = args.get("since") ? args.get("since")->as_int().value_or(0) : 0;
      int64_t limit = args.get("limit") ? args.get("limit")->as_int().value_or(-1) : 200;
      if (since < 0 || limit < 1 || limit > 2000)
        return answer(false,error_value("E_INVALID_ARGUMENT","invalid cursor or limit"));
      Value entries = Value::array(), v = Value::object();
      int64_t cursor = next;
      for (const auto &event : stream) {
        auto seq = *event.get(is_audit ? "seq" : "eventSeq")->as_int();
        if (seq < since) continue;
        if (entries.items().size() >= static_cast<size_t>(limit)) { cursor = seq; break; }
        entries.push(event);
      }
      v.set("entries", std::move(entries));
      v.set("cursor", Value::number(cursor));
      int64_t first = next - static_cast<int64_t>(stream.size());
      v.set("dropped", Value::number(since > 0 && first > since ? first - since : 0));
      answer(true, v);
    } else if (op == "session.info") {
      Value v = session_json(info);
      Value wl = Value::array();
      for (const auto &w : windows) wl.push(Value::string(w));
      v.set("windows", std::move(wl));
      v.set("runtimePid", Value::number(static_cast<int64_t>(runtime_pid)));
      if (vite_pid > 0) v.set("devServerPid", Value::number(static_cast<int64_t>(vite_pid)));
      v.set("logCursor", Value::number(static_cast<int64_t>(next_log)));
      v.set("updates", Value::number(static_cast<int64_t>(next_update - 1)));
      answer(true, v);
    } else if (op == "app.windows") {
      runtime_request("windows", Value::object(), 10000, answer);
    } else if (op == "ui.snapshot" || op == "ui.find" || op == "ui.waitFor") {
      if (op != "ui.snapshot" && str_arg(args, "find").empty())
        return answer(false, error_value("E_INVALID_ARGUMENT", "find must not be empty"));
      Value a = Value::object();
      for (const char *k : {"find", "depth", "scope", "gen", "mode", "boxes", "timeoutMs"})
        if (const Value *x = args.get(k)) a.set(k, *x);
      page_request(window, op == "ui.waitFor" ? "waitFor" : "snapshot", std::move(a), 15000, answer);
    } else if (op == "ui.act") {
      Value a = Value::object();
      for (const char *k : {"action", "ref", "gen", "text", "key", "value", "dx", "dy", "to"})
        if (const Value *x = args.get(k)) a.set(k, *x);
      uint64_t cursor = next_log;
      page_request(window, "act", std::move(a), 15000, [this, answer, cursor](bool ok, const Value &v) {
        if (!ok) return answer(false, v);
        Value out = v.is_object() ? v : Value::object();
        Value ev = logs_since(cursor, "warn", "", 50);
        out.set("events", *ev.get("entries"));
        out.set("logCursor", *ev.get("cursor"));
        answer(true, out);
      });
    } else if (op == "ui.screenshot") {
      Value a = Value::object();
      if (!window.empty()) a.set("window", Value::string(window));
      runtime_request("screenshot", std::move(a), 15000, answer);
    } else if (op == "dev.eval") {
      Value a = Value::object();
      if (!window.empty()) a.set("window", Value::string(window));
      a.set("js", Value::string(str_arg(args, "js")));
      runtime_request("eval", std::move(a), 10000, [answer](bool ok, const Value &v) {
        if (ok) {
          Value out = Value::object();
          out.set("result", v);
          return answer(true, out);
        }
        answer(false, v);
      }, true);
    } else if (op == "dev.call") {
      // A registry operation called from the page, so the window's
      // capabilities apply exactly as they would to the app's own code.
      const Value *opv = args.get("operation");
      const Value *av = args.get("args");
      if (!opv || !opv->is_string()) return answer(false, error_value("E_INVALID_ARGUMENT", "operation is required"));
      Value a = Value::object();
      if (!window.empty()) a.set("window", Value::string(window));
      a.set("js", Value::string("window.__tureen.invoke(" + json::write(*opv) + "," +
                                (av ? json::write(*av) : std::string("{}")) + ")"));
      runtime_request("eval", std::move(a), 30000, [answer](bool ok, const Value &v) {
        if (ok) {
          Value out = Value::object();
          out.set("result", v);
          return answer(true, out);
        }
        answer(false, v);
      }, true);
    } else if (op == "logs.query") {
      const Value *since = args.get("since");
      const Value *limit = args.get("limit");
      uint64_t s = since && since->is_number() ? static_cast<uint64_t>(since->as_int().value_or(0)) : 0;
      size_t l = limit && limit->is_number() ? static_cast<size_t>(limit->as_int().value_or(200)) : 200;
      answer(true, logs_since(s, str_arg(args, "level"), str_arg(args, "source"), std::min<size_t>(l, 2000)));
    } else if (op == "dev.updates") {
      const Value *since = args.get("since");
      int64_t s = since && since->is_number() ? since->as_int().value_or(0) : 0;
      Value list = Value::array();
      for (const auto &u : updates)
        if (u.get("seq")->as_int().value_or(0) >= s) list.push(u);
      Value out = Value::object();
      out.set("updates", std::move(list));
      out.set("cursor", Value::number(static_cast<int64_t>(next_update)));
      answer(true, out);
    } else if (op == "dev.reload") {
      const Value *lv = args.get("level");
      int64_t level = lv && lv->is_number() ? lv->as_int().value_or(2) : 2;
      if (level != 2 && level != 3) return answer(false, error_value("E_INVALID_ARGUMENT", "level must be 2 or 3"));
      int64_t t = now_ms();
      runtime_request(level == 3 ? "manifest" : "reload", Value::object(), 15000,
                      [this, answer, level, t](bool ok, const Value &v) {
                        if (ok) record_update(static_cast<int>(level), "requested", {}, t, t, now_ms(), true);
                        answer(ok, v);
                      });
    } else if (op == "session.stop") {
      answer(true, Value::object());
      stop("stopped by a client");
    } else {
      answer(false, error_value("E_UNSUPPORTED", "unknown operation " + op));
    }
  }

  // ---- runtime messages ----
  void handle_runtime(Conn &c, const Value &msg) {
    const Value *id = msg.get("id");
    if (c.runtime && id && id->is_number()) {
      uint64_t rid = static_cast<uint64_t>(id->as_int().value_or(0));
      auto it = pending.find(rid);
      if (it == pending.end()) return;
      auto p = std::move(it->second);
      pending.erase(it);
      const Value *ok = msg.get("ok");
      bool good = ok && ok->is_bool() && ok->as_bool();
      const Value *v = msg.get(good ? "value" : "error");
      p.done(good, v ? *v : Value());
      return;
    }
    std::string type = str_arg(msg, "type");
    if (type == "hello") {
      if (str_arg(msg, "token") != token) {
        log("error", "tureen", "a process connected with a wrong session token; closing it");
        close_conn(c.fd);
        return;
      }
      c.runtime = true;
      runtime_conn = c.id;
      on_runtime_ready(msg);
    } else if (type == "page") {
      const Value *m = msg.get("msg");
      if (!m || !m->is_object()) return;
      on_page(str_arg(msg, "window"), *m);
    } else if (type == "window-closed") {
      stop("the last window was closed");
    }
  }

  void on_page(const std::string &window, const Value &m) {
    std::string k = str_arg(m, "k");
    if (k == "log") {
      std::string level = str_arg(m, "level");
      std::string text = str_arg(m, "text");
      log(level.empty() ? "log" : level, str_arg(m, "source").empty() ? "console" : "console " + str_arg(m, "source"),
          text, window);
    } else if (k == "ready") {
      windows.insert(window);
      log("debug", "tureen", "page loaded: " + str_arg(m, "url"), window);
      const Value *at = m.get("at");
      int64_t applied = at && at->is_number() ? at->as_int().value_or(now_ms()) : now_ms();
      fail_page_requests(window, applied, "the page reloaded before answering; retry");
      if (!change && mode != "static") early.push_back({applied, false, {}});
      if (change && (change->level == 0 || change->level == 2)) {
        record_update(2, change->level == 2 ? "reload" : "dev-server-reload", change->files, change->write_ms,
                      change->detect_ms, applied, true);
        change.reset();
      }
    } else if (k == "vite") {
      std::string kind = str_arg(m, "kind");
      const Value *at = m.get("at");
      int64_t applied = at && at->is_number() ? at->as_int().value_or(now_ms()) : now_ms();
      if (kind == "update" && change && change->level == 0) {
        record_update(1, "hmr", change->files, change->write_ms, change->detect_ms, applied, true);
        change.reset();
      } else if (kind == "update" && !change) {
        const Value *paths = m.get("paths");
        for (const auto &p : paths && paths->is_array() ? paths->items() : std::vector<Value>{})
          if (p.is_string()) early.push_back({applied, true, project_path(p.text())});
      } else if (kind == "error") {
        log("error", "vite", str_arg(m, "text"), window);
      }
    }
  }

  void on_runtime_ready(const Value &hello) {
    info.url = str_arg(hello, "url");
    // Publish the session only once the runtime is connected.
    Value v = session_json(info);
    v.set("socket", Value::string(info.socket));
    std::string tmp = info_path + ".tmp";
    if (!write_file(tmp, json::write(v)) || ::rename(tmp.c_str(), info_path.c_str()) != 0)
      log("error", "tureen", "cannot write the session file");
    Value ev = session_json(info);
    ev.set("type", Value::string("ready"));
    ev.set("runtimeVersion", hello.get("version") ? *hello.get("version") : Value());
    emit(ev);
    status.state = "running";
    status.url = info.url;
    status.runtime = str_arg(hello, "version");
    human("tureen dev: session " + info.id + " ready (" + info.mode + ", " + info.url + ")");
    if (ready_fd >= 0) {
      Value r = session_json(info);
      r.set("ok", Value::boolean(true));
      write_all(ready_fd, json::write(r) + "\n");
      ::close(ready_fd);
      ready_fd = -1;
    }
  }

  // ---- file watching and update levels ----
  void scan(const std::string &rel, std::map<std::string, FileState> &out, size_t &count) {
    std::string dir = rel.empty() ? project : join_path(project, rel);
    DIR *d = ::opendir(dir.c_str());
    if (!d) return;
    while (dirent *e = ::readdir(d)) {
      std::string name = e->d_name;
      // Hidden entries, dependencies and Vite's temporary config bundles.
      if (name.empty() || name[0] == '.' || name == "node_modules" || name.find(".timestamp-") != std::string::npos)
        continue;
      std::string r = rel.empty() ? name : rel + "/" + name;
      struct stat st {};
      if (::lstat(join_path(project, r).c_str(), &st) != 0) continue;
      if (S_ISDIR(st.st_mode)) {
        scan(r, out, count);
      } else if (S_ISREG(st.st_mode)) {
        if (++count > 20000) {
          files_truncated = true;
          continue;
        }
#if defined(__APPLE__)
        int64_t mt = int64_t(st.st_mtimespec.tv_sec) * 1000 + st.st_mtimespec.tv_nsec / 1000000;
#else
        int64_t mt = int64_t(st.st_mtim.tv_sec) * 1000 + st.st_mtim.tv_nsec / 1000000;
#endif
        out[r] = FileState{mt, static_cast<int64_t>(st.st_size)};
      }
    }
    ::closedir(d);
  }

  void watch_tick(bool initial) {
    std::map<std::string, FileState> now_files;
    size_t count = 0;
    scan("", now_files, count);
    if (initial) {
      files = std::move(now_files);
      if (files_truncated) log("warn", "tureen", "more than 20000 files: some changes are not watched");
      return;
    }
    std::vector<std::string> changed;
    int64_t write_ms = 0;
    for (const auto &f : now_files) {
      auto it = files.find(f.first);
      if (it == files.end() || it->second.mtime_ms != f.second.mtime_ms || it->second.size != f.second.size) {
        changed.push_back(f.first);
        write_ms = std::max(write_ms, f.second.mtime_ms);
      }
    }
    for (const auto &f : files)
      if (!now_files.count(f.first)) changed.push_back(f.first);
    files = std::move(now_files);
    if (changed.empty()) return;
    locations.clear();
    int64_t detect = now_ms();
    if (write_ms == 0 || write_ms > detect) write_ms = detect;
    on_changes(changed, write_ms, detect);
  }

  void on_changes(const std::vector<std::string> &changed, int64_t write_ms, int64_t detect) {
    bool manifest_changed = false;
    std::vector<std::string> front, css;
    std::string prefix = root_rel == "." ? "" : root_rel + "/";
    for (const auto &f : changed) {
      if (f == "tureen.json") {
        manifest_changed = true;
      } else if (mode == "static") {
        if (!prefix.empty() && f.compare(0, prefix.size(), prefix) != 0) continue;
        front.push_back(f);
        if (ext_of(f) == ".css") css.push_back("/" + f.substr(prefix.size()));
      } else {
        front.push_back(f);
      }
    }
    if (manifest_changed) {
      // Level 3: the runtime re-reads tureen.json and recreates windows.
      change.reset();
      std::vector<std::string> all = front;
      all.insert(all.begin(), "tureen.json");
      windows.clear();
      fail_page_requests("", now_ms(), "the windows were recreated before answering; retry");
      runtime_request("manifest", Value::object(), 15000, [this, all, write_ms, detect](bool ok, const Value &v) {
        const Value *m = v.get("message");
        record_update(3, "manifest", all, write_ms, detect, now_ms(), ok, ok ? "" : (m ? m->text() : "failed"));
      });
      return;
    }
    if (front.empty()) return;
    if (mode != "static") {
      // The dev server decides between HMR and a reload; the page reports.
      // It may already have: Vite can apply a change before the next scan.
      int64_t now = now_ms();
      while (!early.empty() && early.front().at < now - 3000) early.pop_front();
      // HMR first: a page load in the window may be unrelated.
      for (bool want_hmr : {true, false}) {
        for (auto it = early.begin(); it != early.end(); ++it) {
          // Both clocks are this machine's wall clock in ms; 1 ms covers rounding.
          if (it->hmr != want_hmr || it->at + 1 < write_ms) continue;
          bool hit = !it->hmr;
          for (const auto &f : front) hit = hit || f == it->path;
          if (!hit) continue;
          record_update(it->hmr ? 1 : 2, it->hmr ? "hmr" : "dev-server-reload", front, write_ms, detect,
                        std::max(it->at, write_ms), true);
          early.erase(early.begin(), it + 1);
          return;
        }
      }
      if (change) {
        change->files.insert(change->files.end(), front.begin(), front.end());
        change->deadline = detect + 5000;
      } else {
        change = Change{front, write_ms, detect, detect + 5000, 0};
      }
      return;
    }
    if (css.size() == front.size()) {
      // Level 1 without a dev server: swap the changed stylesheets.
      page_request("", "css", [&] {
        Value a = Value::object();
        Value p = Value::array();
        for (const auto &c : css) p.push(Value::string(c));
        a.set("paths", std::move(p));
        return a;
      }(), 5000, [this, front, write_ms, detect](bool ok, const Value &v) {
        const Value *n = ok ? v.get("applied") : nullptr;
        if (n && n->is_number() && n->as_int().value_or(0) > 0) {
          const Value *at = v.get("at");
          record_update(1, "css", front, write_ms, detect, at && at->is_number() ? at->as_int().value_or(now_ms()) : now_ms(),
                        true);
          return;
        }
        reload(front, write_ms, detect);  // the stylesheet is not linked: reload
      });
      return;
    }
    reload(front, write_ms, detect);
  }

  void reload(const std::vector<std::string> &front, int64_t write_ms, int64_t detect) {
    change = Change{front, write_ms, detect, now_ms() + 10000, 2};
    runtime_request("reload", Value::object(), 5000, [this](bool ok, const Value &v) {
      if (ok || !change) return;
      const Value *m = v.get("message");
      record_update(2, "reload", change->files, change->write_ms, change->detect_ms, now_ms(), false,
                    m ? m->text() : "reload failed");
      change.reset();
    });
  }

  // ---- lifecycle ----
  void stop(const std::string &why) {
    if (stopping) return;
    stopping = true;
    stop_reason = why;
  }

  void close_conn(int fd) {
    auto it = conns.find(fd);
    if (it == conns.end()) return;
    if (it->second.runtime) {
      runtime_conn = 0;
      if (!stopping) {
        exit_code = 1;
        stop("the dev runtime disconnected");
      }
    }
    ::close(fd);
    conns.erase(it);
  }

  void drain_output(int &fd, std::string &buf, const char *source) {
    char chunk[8192];
    for (;;) {
      ssize_t n = ::read(fd, chunk, sizeof chunk);
      if (n < 0 && errno == EINTR) continue;
      if (n < 0 && errno == EAGAIN) break;
      if (n <= 0) {
        if (!buf.empty()) log("info", source, buf);
        buf.clear();
        ::close(fd);
        fd = -1;
        break;
      }
      buf.append(chunk, static_cast<size_t>(n));
      size_t nl;
      while ((nl = buf.find('\n')) != std::string::npos) {
        std::string line = buf.substr(0, nl);
        buf.erase(0, nl + 1);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty()) continue;
        std::string lower = line;
        for (auto &ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        std::string level = lower.find("error") != std::string::npos ? "error"
                            : lower.find("warn") != std::string::npos ? "warn"
                                                                      : "info";
        log(level, source, line);
      }
      if (buf.size() > 65536) {
        log("info", source, buf);
        buf.clear();
      }
    }
  }

  void read_conn(Conn &c) {
    char chunk[65536];
    ssize_t n = ::read(c.fd, chunk, sizeof chunk);
    if (n < 0 && (errno == EINTR || errno == EAGAIN)) return;
    if (n <= 0) {
      close_conn(c.fd);
      return;
    }
    c.in.append(chunk, static_cast<size_t>(n));
    if (c.in.size() > (16u << 20)) {
      close_conn(c.fd);
      return;
    }
    int fd = c.fd;
    size_t nl;
    while (conns.count(fd) && (nl = conns[fd].in.find('\n')) != std::string::npos) {
      std::string line = conns[fd].in.substr(0, nl);
      conns[fd].in.erase(0, nl + 1);
      json::Limits lim;
      lim.max_bytes = 16u << 20;
      auto pr = json::parse(line, lim);
      if (!pr.ok() || !pr.value.is_object()) continue;
      Conn &cc = conns[fd];
      // The first line of the runtime is its hello; everything after
      // comes from it. Clients never send "type".
      const Value *type = pr.value.get("type");
      if (cc.runtime || (type && type->is_string() && type->text() == "hello"))
        handle_runtime(cc, pr.value);
      else if (!type)
        handle_client(cc, pr.value);
    }
  }

  void expire() {
    int64_t now = now_ms();
    for (auto it = pending.begin(); it != pending.end();) {
      if (it->second.deadline > now) {
        ++it;
        continue;
      }
      auto p = std::move(it->second);
      it = pending.erase(it);
      p.done(false, error_value("E_TIMEOUT", "the dev runtime did not answer in time"));
    }
    if (change && change->deadline <= now) {
      if (change->level == 2)
        record_update(2, "reload", change->files, change->write_ms, change->detect_ms, now, false,
                      "no page load observed");
      else
        log("debug", "tureen", "no update observed for " + change->files.front());
      change.reset();
    }
  }

  int loop() {
    int64_t next_scan = now_ms() + 50;
    int64_t runtime_deadline = now_ms() + 30000;
    while (!stopping) {
#ifdef TUREEN_INSPECTOR
      inspector.tick();
#endif
      if (g_stop) stop("interrupted");
      std::vector<pollfd> pf;
      if (test_lifetime_fd >= 0) pf.push_back({test_lifetime_fd, POLLIN, 0});
      pf.push_back({listen_fd, POLLIN, 0});
      for (auto &c : conns) pf.push_back({c.first, POLLIN, 0});
      if (runtime_out >= 0) pf.push_back({runtime_out, POLLIN, 0});
      if (vite_out >= 0) pf.push_back({vite_out, POLLIN, 0});
      int wait = static_cast<int>(std::max<int64_t>(0, next_scan - now_ms()));
      int n = ::poll(pf.data(), pf.size(), wait);
      if (n < 0 && errno != EINTR) break;
      for (const auto &p : pf) {
        if (!(p.revents & (POLLIN | POLLHUP | POLLERR))) continue;
        if (p.fd == test_lifetime_fd) {
          stop("test runner disconnected");
        } else if (p.fd == listen_fd) {
          int fd = ::accept(listen_fd, nullptr, nullptr);
          if (fd >= 0) {
            set_cloexec(fd);
            Conn c;
            c.id = next_conn++;
            c.fd = fd;
            conns[fd] = c;
          }
        } else if (p.fd == runtime_out) {
          drain_output(runtime_out, runtime_buf, "runtime");
        } else if (p.fd == vite_out) {
          drain_output(vite_out, vite_buf, "vite");
        } else if (conns.count(p.fd)) {
          read_conn(conns[p.fd]);
        }
      }
      int status = 0;
      if (runtime_pid > 0 && ::waitpid(runtime_pid, &status, WNOHANG) == runtime_pid) {
        runtime_pid = -1;
        if (!stopping) {
          exit_code = 1;
          stop("the dev runtime exited with status " +
               std::to_string(WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status)));
        }
      }
      if (vite_pid > 0 && ::waitpid(vite_pid, &status, WNOHANG) == vite_pid) {
        vite_pid = -1;
        if (!stopping) {
          exit_code = 1;
          stop("the dev server exited");
        }
      }
      if (!runtime_conn && runtime_deadline && now_ms() > runtime_deadline) {
        exit_code = 1;
        stop("the dev runtime did not connect within 30 s");
      }
      if (runtime_conn) runtime_deadline = 0;
      if (now_ms() >= next_scan) {
        watch_tick(false);
        next_scan = now_ms() + 50;
      }
      expire();
      refresh_status();
    }
    return exit_code;
  }

  void shutdown_children() {
    if (runtime_conn) {
      runtime_request("quit", Value::object(), 1000, [](bool, const Value &) {});
    }
    auto wait_for = [](pid_t &pid, int ms) {
      for (int i = 0; pid > 0 && i < ms / 20; i++) {
        int st = 0;
        if (::waitpid(pid, &st, WNOHANG) == pid) {
          pid = -1;
          return;
        }
        ::usleep(20000);
      }
    };
    wait_for(runtime_pid, 2000);
    if (runtime_pid > 0) {
      ::kill(runtime_pid, SIGTERM);
      wait_for(runtime_pid, 2000);
      if (runtime_pid > 0) ::kill(runtime_pid, SIGKILL), wait_for(runtime_pid, 1000);
    }
    if (vite_pid > 0) {
      ::kill(-vite_pid, SIGTERM);
      wait_for(vite_pid, 3000);
      if (vite_pid > 0) ::kill(-vite_pid, SIGKILL), wait_for(vite_pid, 1000);
    }
    for (auto &c : conns) ::close(c.first);
    conns.clear();
    if (listen_fd >= 0) ::close(listen_fd);
    ::unlink(info.socket.c_str());
    ::unlink(info_path.c_str());
  }

  void fail_ready(const Error &e) {
    if (ready_fd < 0) return;
    Value err = Value::object();
    err.set("code", Value::string(e.code));
    err.set("message", Value::string(e.message));
    Value r = Value::object();
    r.set("ok", Value::boolean(false));
    r.set("error", std::move(err));
    r.set("exit", Value::number(e.exit));
    write_all(ready_fd, json::write(r) + "\n");
    ::close(ready_fd);
    ready_fd = -1;
  }
};

const char *kHelp =
    "Usage: tureen dev [options]\n\n"
    "Starts a dev session: the dev runtime with the project's windows, live\n"
    "reload (levels 1-3) and the control socket used by `tureen snapshot`,\n"
    "`tureen act`, `tureen logs` and `tureen mcp serve`.\n\n"
    "Options:\n"
    "  --project <dir>  project root (default: nearest tureen.json)\n"
    "  --detach         run in the background; print the session and exit\n"
    "  --no-vite        serve frontend.root from disk even if Vite is installed\n"
    "  --json           NDJSON events on stdout\n"
    "  --verbose        print every console message\n"
    "  --no-status      no live status view (shown when stdout and stderr are terminals)\n";

}  // namespace

int dev_main(const std::vector<std::string> &argv) {
  std::string perr;
  auto a = parse_args(argv, {"--json", "--detach", "--no-vite", "--verbose", "--quiet", "--no-status", "--help"}, {"--project"}, perr);
  bool json_out = a ? a->has("--json") : false;
  if (!a) return report({"E_USAGE", perr, "tureen dev --help", kUsage}, json_out);
  if (a->has("--help")) {
    std::fputs(kHelp, stdout);
    return 0;
  }
  Error err;
  auto project = project_from(*a, err);
  if (!project) return report(err, json_out);
  auto text = read_file(join_path(*project, "tureen.json"));
  std::string merr;
  auto manifest = text ? parse_manifest(*text, merr) : std::nullopt;
  if (!manifest) return report({"E_CONFIG", "tureen.json: " + (text ? merr : "cannot read"), "", kConfig}, json_out);
  std::string root_path = join_path(*project, manifest->frontend.root);
  std::string mode = "static";
  std::string vite_bin = join_path(*project, "node_modules/.bin/vite");
  if (!manifest->frontend.dev_url.empty()) {
    mode = "url";
  } else if (!a->has("--no-vite") && (manifest->frontend.dev_server == "vite" ||
                                      (manifest->frontend.dev_server == "auto" && is_file(vite_bin)))) {
    if (!is_file(vite_bin))
      return report({"E_VITE_MISSING", "frontend.devServer is \"vite\" but node_modules/.bin/vite is missing",
                     "run `npm install`", kEnvironment},
                    json_out);
    mode = "vite";
  }
  if (mode == "static" && !is_dir(root_path))
    return report({"E_CONFIG", "frontend.root \"" + manifest->frontend.root + "\" is not a directory", "", kConfig},
                  json_out);
  auto runtime_bin = find_dev_runtime(&*project);
  if (!runtime_bin)
    return report({"E_RUNTIME_MISSING", "tureen-dev-runtime not found next to tureen, in the store or on PATH",
                   "run `tureen runtime fetch --flavor dev`, or set TUREEN_DEV_RUNTIME to its path", kEnvironment},
                  json_out);
  auto dir = session_dir(err);
  if (!dir) return report(err, json_out);

  Host h;
  if (const char *fd = std::getenv("TUREEN_TEST_LIFETIME_FD")) {
    int n = -1;
    const char *end = fd + std::strlen(fd);
    auto parsed = std::from_chars(fd, end, n);
    struct stat st{};
    if (parsed.ec == std::errc() && parsed.ptr == end && n >= 3 && !fstat(n, &st) && S_ISFIFO(st.st_mode)) {
      h.test_lifetime_fd = n;
      set_cloexec(n);
    }
  }
  h.json_out = json_out;
  h.verbose = a->has("--verbose");
  h.project = *project;
  h.manifest = *manifest;
  h.mode = mode;
  h.root_rel = manifest->frontend.root;
  // Reserve a runner's isolated session before publishing its socket.
  if (const char *mode = std::getenv("TUREEN_TEST_MODE"); mode && *mode) {
    const char *owner = std::getenv("TUREEN_LOCK_OWNER");
    const char *label = std::getenv("TUREEN_LOCK_LABEL");
    if (owner && *owner) h.lock.claim(owner,label ? label : "test",false);
  }
  h.info.id = "s_" + random_hex(4);
  h.info.project = *project;
  h.info.mode = mode;
  h.info.socket = join_path(*dir, h.info.id + ".sock");
  h.info.started_ms = now_ms();
  h.info_path = join_path(*dir, h.info.id + ".json");
  h.token = random_hex(16);

  ::signal(SIGPIPE, SIG_IGN);
  if (a->has("--detach")) {
    int p[2];
    if (::pipe(p) != 0) return report({"E_INTERNAL", "pipe failed", "", kFailure}, json_out);
    std::fflush(stdout);
    pid_t pid = ::fork();
    if (pid < 0) return report({"E_INTERNAL", "fork failed", "", kFailure}, json_out);
    if (pid > 0) {
      ::close(p[1]);
      std::string line;
      char c;
      int64_t deadline = now_ms() + 90000;
      while (now_ms() < deadline) {
        pollfd pf{p[0], POLLIN, 0};
        if (::poll(&pf, 1, 500) <= 0) continue;
        ssize_t n = ::read(p[0], &c, 1);
        if (n <= 0 || c == '\n') break;
        line += c;
      }
      ::close(p[0]);
      auto pr = json::parse(line);
      if (!pr.ok() || !pr.value.is_object())
        return report({"E_SESSION_START", "the session did not start; see " + join_path(*dir, h.info.id + ".log"), "",
                       kFailure},
                      json_out);
      const Value *ok = pr.value.get("ok");
      if (ok && ok->is_bool() && ok->as_bool()) {
        if (json_out) {
          std::printf("%s\n", line.c_str());
        } else {
          std::printf("session %s started (%s)\n", h.info.id.c_str(), mode.c_str());
        }
        return 0;
      }
      const Value *e = pr.value.get("error");
      const Value *x = pr.value.get("exit");
      Error fe{e && e->get("code") ? e->get("code")->text() : "E_SESSION_START",
               e && e->get("message") ? e->get("message")->text() : "the session did not start", "",
               x && x->is_number() ? static_cast<int>(x->as_int().value_or(1)) : 1};
      return report(fe, json_out);
    }
    ::close(p[0]);
    ::setsid();
    std::string logp = join_path(*dir, h.info.id + ".log");
    int lf = ::open(logp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    int nul = ::open("/dev/null", O_RDONLY);
    if (nul >= 0) ::dup2(nul, 0);
    if (lf >= 0) {
      ::dup2(lf, 1);
      ::dup2(lf, 2);
    }
    h.json_out = true;
    h.ready_fd = p[1];
    set_cloexec(p[1]);
  }
  h.info.pid = ::getpid();

  // Session socket, user-only.
  ::unlink(h.info.socket.c_str());
  h.listen_fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  if (h.listen_fd < 0 || h.info.socket.size() >= sizeof addr.sun_path) {
    Error e{"E_SESSION_DIR", "session socket path too long: " + h.info.socket, "", kEnvironment};
    h.fail_ready(e);
    return report(e, h.json_out);
  }
  set_cloexec(h.listen_fd);
  std::memcpy(addr.sun_path, h.info.socket.c_str(), h.info.socket.size() + 1);
  mode_t old = ::umask(0177);
  int b = ::bind(h.listen_fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr);
  ::umask(old);
  if (b != 0 || ::listen(h.listen_fd, 16) != 0) {
    Error e{"E_SESSION_DIR", std::string("cannot listen on the session socket: ") + std::strerror(errno), "",
            kEnvironment};
    h.fail_ready(e);
    return report(e, h.json_out);
  }
  set_nonblock(h.listen_fd);
  ::signal(SIGINT, on_signal);
  ::signal(SIGTERM, on_signal);
  ::signal(SIGHUP, on_signal);

  Value ev = session_json(h.info);
  ev.set("type", Value::string("session"));
  h.emit(ev);

  std::string url;
  if (mode == "url") {
    url = manifest->frontend.dev_url;
    size_t path = url.find('/', 8);
    if (path != std::string::npos) url = url.substr(0, path);
  } else if (mode == "vite") {
    int port = free_loopback_port();
    h.vite_pid = spawn({vite_bin, "--host", "127.0.0.1", "--port", std::to_string(port), "--strictPort",
                        "--clearScreen", "false"},
                       *project, {}, true, h.vite_out);
    url = "http://127.0.0.1:" + std::to_string(port);
    h.human("tureen dev: starting Vite on " + url);
    int64_t deadline = now_ms() + 60000;
    while (!port_open(port)) {
      int st = 0;
      if (h.vite_out >= 0) h.drain_output(h.vite_out, h.vite_buf, "vite");
      if (h.vite_pid <= 0 || ::waitpid(h.vite_pid, &st, WNOHANG) == h.vite_pid || now_ms() > deadline || g_stop) {
        h.vite_pid = -1;
        Error e{"E_DEV_SERVER", "Vite did not start; see `tureen logs` output above", "", kEnvironment};
        for (const auto &l : h.logs) h.human("vite: " + l.text);
        h.fail_ready(e);
        h.shutdown_children();
        return report(e, h.json_out);
      }
      ::usleep(50000);
    }
  }
  h.info.url = url.empty() ? "tureen://app" : url;

  std::vector<std::pair<std::string, std::string>> env = {
      {"TUREEN_PROJECT", *project}, {"TUREEN_DEV_SOCKET", h.info.socket}, {"TUREEN_DEV_TOKEN", h.token}};
  if (!url.empty()) env.emplace_back("TUREEN_DEV_URL", url);
  h.runtime_pid = spawn({*runtime_bin}, *project, env, false, h.runtime_out);
  if (h.runtime_pid < 0) {
    Error e{"E_RUNTIME_START", "cannot start " + *runtime_bin, "", kEnvironment};
    h.fail_ready(e);
    h.shutdown_children();
    return report(e, h.json_out);
  }
  if (!h.json_out && !a->has("--no-status") && h.status.enable()) {
    h.status.app = manifest->app.name + " (" + manifest->app.id + " " + manifest->app.version + ")";
    h.status.session = h.info.id;
    h.status.mode = mode;
    h.status.url = h.info.url;
    h.status.started_ms = h.info.started_ms;
  }
  h.watch_tick(true);
  int rc = h.loop();
  h.status.close();
  if (!h.stop_reason.empty()) h.human("tureen dev: " + h.stop_reason);
  if (h.ready_fd >= 0) {
    std::string tail;
    for (const auto &l : h.logs)
      if (l.level == "error") tail = l.text;
    h.fail_ready({"E_SESSION_START", h.stop_reason + (tail.empty() ? "" : ": " + tail), "", kFailure});
  }
  h.shutdown_children();
  Value res = Value::object();
  res.set("type", Value::string("result"));
  res.set("ok", Value::boolean(rc == 0));
  res.set("reason", Value::string(h.stop_reason));
  h.emit(res);
  return rc;
}

#endif

}  // namespace tureen::cli
