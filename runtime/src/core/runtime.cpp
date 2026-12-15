// Runtime core: IPC bridge, custom scheme routing, streams, events, timers.
// Implements specs/core/IPC.md. All state is owned by the main thread; the
// task pool only runs blocking handlers and stream producers.
#include "runtime.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <thread>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "asset_file.h"
#include "window_state.h"

namespace tureen {

// Generated from src/js/bridge.js at build time.
extern "C" const unsigned char tureen_bridge_js[];
extern "C" const size_t tureen_bridge_js_len;

namespace {

// Shared with a PAL streamed response: the callback and release may run on a
// PAL worker thread, and release runs when the WebView drops the response.
struct AssetStream {
  std::unique_ptr<asset::LocalFile> file;
  uint64_t base = 0;
  uint64_t length = 0;
  std::mutex mu;
};

size_t asset_stream_read(void *raw, uint64_t offset, uint8_t *buf, size_t len) {
  auto *s = static_cast<AssetStream *>(raw);
  if (!s || !s->file || !buf || !len || offset >= s->length) return 0;
  uint64_t remaining = s->length - offset;
  size_t want = len;
  if (want > remaining) want = static_cast<size_t>(remaining);
  if (want > (64u << 10)) want = 64u << 10;
  std::lock_guard<std::mutex> lock(s->mu);
  return s->file->read_into(s->base + offset, buf, want) ? want : 0;
}

void asset_stream_release(void *raw) { delete static_cast<AssetStream *>(raw); }

}  // namespace

// ---- task pool -----------------------------------------------------------------

class TaskPool {
 public:
  TaskPool(size_t threads, size_t queue) : max_queue_(queue) {
    for (size_t i = 0; i < threads; i++) workers_.emplace_back([this] { loop(); });
  }
  ~TaskPool() {
    {
      std::lock_guard<std::mutex> l(m_);
      stop_ = true;
      q_.clear();
    }
    cv_.notify_all();
    for (auto &t : workers_) t.join();
  }
  bool submit(std::function<void()> fn) {
    {
      std::lock_guard<std::mutex> l(m_);
      if (stop_ || q_.size() >= max_queue_) return false;
      q_.push_back(std::move(fn));
    }
    cv_.notify_one();
    return true;
  }

 private:
  void loop() {
    for (;;) {
      std::function<void()> fn;
      {
        std::unique_lock<std::mutex> l(m_);
        cv_.wait(l, [this] { return stop_ || !q_.empty(); });
        if (stop_) return;
        fn = std::move(q_.front());
        q_.pop_front();
      }
      fn();
    }
  }
  size_t max_queue_;
  std::mutex m_;
  std::condition_variable cv_;
  std::deque<std::function<void()>> q_;
  std::vector<std::thread> workers_;
  bool stop_ = false;
};

// ---- state ----------------------------------------------------------------------

struct CallState {
  std::unique_ptr<json::Value> trace;
  int64_t started_ns = 0;
  int64_t id = 0;
  uint64_t window_id = 0;
  tureen_reply *reply = nullptr;            // message channel
  tureen_scheme_request *scheme = nullptr;  // byte channel
  uint64_t timer = 0;
  std::shared_ptr<std::atomic<bool>> cancel = std::make_shared<std::atomic<bool>>(false);
  bool done = false;  // main thread only
  std::function<void()> on_cancel;
  void request_cancel() {
    cancel->store(true, std::memory_order_release);
    auto fn = std::move(on_cancel);
    if (fn) fn();
  }
  json::Value args;
  std::string body;
};

struct Chunk {
  std::string data;
  bool last = false;
};

struct StreamState {
  uint64_t id = 0;
  uint64_t window_id = 0;
  StreamProducer producer;
  std::string mime;
  uint64_t next_seq = 0;  // next chunk to produce
  uint64_t acked = 0;     // chunks the page has consumed
  bool producing = false;
  bool finished = false;  // last chunk produced
  bool closed = false;
  std::map<uint64_t, Chunk> ready;                      // produced, not requested yet
  std::map<uint64_t, tureen_scheme_request *> waiting;  // requested, not produced yet
  uint64_t idle_timer = 0;
  std::shared_ptr<std::atomic<bool>> cancel = std::make_shared<std::atomic<bool>>(false);
};

struct EventRate {
  int64_t window_start = 0;
  uint32_t count = 0;
  std::optional<json::Value> pending;
  uint64_t flush_timer = 0;
};

struct WindowState {
  uint64_t id = 0;
  tureen_window *pal = nullptr;
  std::string label, title;
  bool from_manifest = false;  // created from tureen.json windows[]
  bool visible = true;
  bool close_guard = false;    // ask the page before closing (ADR 0016)
  bool close_pending = false;  // one window.close-requested is unanswered
  // Window state (P5a): persist geometry under the label. `normal` keeps the
  // last non-maximized geometry so saving a maximized window does not turn
  // the restored size into the full-screen size.
  bool persist_state = false;
  winstate::Entry normal;
  bool normal_valid = false;
  uint64_t state_timer = 0;
  std::unordered_map<int64_t, std::shared_ptr<CallState>> calls;
  std::map<uint64_t, std::shared_ptr<StreamState>> streams;
  std::map<std::string, EventRate> rates;
};

struct OpEntry {
  OpOptions opts;
  Handler handler;
};

enum class TimerKind : uint8_t { CallTimeout, StreamIdle, EventFlush, WindowState };

struct TimerArg {
  RuntimeImpl *im;
  TimerKind kind;
  uint64_t window_id;
  uint64_t key;  // call id or stream id
  std::string name;
  uint64_t handle = 0;
};

struct Envelope {
  std::string kind;
  const json::Value *id = nullptr;
  std::string op;
  const json::Value *args = nullptr;
  std::optional<int64_t> timeout_ms;
  std::string name;
  const json::Value *payload = nullptr;
  std::string error;
};

static std::thread::id g_main_thread;
static bool on_main_thread() { return std::this_thread::get_id() == g_main_thread; }

static std::string result_envelope(const json::Value *id, const Result &r) {
  std::string o = "{\"k\":\"result\",\"id\":";
  if (id)
    json::write(o, *id);
  else
    o += "null";
  if (r.kind == Result::Kind::Error) {
    o += ",\"ok\":false,\"error\":{\"code\":";
    json::write_string(o, r.code);
    o += ",\"message\":";
    json::write_string(o, r.message);
    if (!r.details.is_null()) {
      o += ",\"details\":";
      json::write(o, r.details);
    }
    o += "}}";
  } else {
    o += ",\"ok\":true,\"value\":";
    json::write(o, r.value);
    o.push_back('}');
  }
  return o;
}

static void reply_now(tureen_reply *reply, const std::string &s) {
  tureen_pal_reply(reply, reinterpret_cast<const uint8_t *>(s.data()), s.size());
}

// Validates the logical envelope of specs/core/IPC.md#message-model.
static bool decode_envelope(const json::Value &root, Envelope &e) {
  if (!root.is_object()) {
    e.error = "message is not an object";
    return false;
  }
  const json::Value *k = root.get("k");
  if (!k || !k->is_string()) {
    e.error = "missing kind";
    return false;
  }
  e.kind = k->text();
  auto only = [&](std::initializer_list<std::string_view> keys) {
    for (const auto &f : root.fields()) {
      if (std::find(keys.begin(), keys.end(), f.first) == keys.end()) {
        e.error = "unknown key";
        return false;
      }
    }
    return true;
  };
  auto take_id = [&] {
    const json::Value *v = root.get("id");
    auto n = v ? v->as_int() : std::nullopt;
    if (!n || *n < 0) {
      e.error = "id must be a non-negative safe integer";
      return false;
    }
    e.id = v;
    return true;
  };
  if (e.kind == "call") {
    if (!take_id() || !only({"k", "id", "op", "args", "timeoutMs"})) return false;
    const json::Value *op = root.get("op");
    if (!op || !op->is_string() || !valid_op_name(op->text())) {
      e.error = "invalid op name";
      return false;
    }
    e.op = op->text();
    e.args = root.get("args");
    if (e.args && !e.args->is_object()) {
      e.error = "args must be an object";
      return false;
    }
    if (const json::Value *t = root.get("timeoutMs")) {
      auto n = t->as_int();
      if (!n || *n < 1) {
        e.error = "timeoutMs must be a positive integer";
        return false;
      }
      e.timeout_ms = *n;
    }
    return true;
  }
  if (e.kind == "cancel") return take_id() && only({"k", "id"});
  if (e.kind == "event") {
    if (!only({"k", "name", "payload"})) return false;
    const json::Value *n = root.get("name");
    if (!n || !n->is_string() || n->text().empty() || n->text().size() > 128) {
      e.error = "invalid event name";
      return false;
    }
    e.name = n->text();
    e.payload = root.get("payload");
    return true;
  }
  e.error = "unknown kind";
  return false;
}

// ---- implementation ----------------------------------------------------------------

struct RuntimeImpl {
  std::shared_ptr<int> lifetime = std::make_shared<int>(0);
  Runtime *rt = nullptr;
  Limits lim;
  std::unordered_map<std::string, OpEntry> ops;
  std::map<std::string, std::vector<std::function<void(uint64_t, const json::Value &)>>> listeners;
  AssetLookup assets;
  Authorizer authorize;
  policy::Policy policy;
  bool dev_mode = false;
  std::function<void(json::Value)> dev_trace;
  std::function<void()> last_window_closed;
  std::vector<std::function<void(uint64_t)>> window_closed;
  std::vector<std::function<void(uint64_t)>> document_changed;
  std::vector<std::function<void(uint64_t)>> geometry_changed;
  std::shared_ptr<SurfaceManager> surface_manager;
  std::map<uint64_t, std::vector<SessionGrant>> grants;  // by window id
  uint64_t next_grant = 1;
  std::vector<std::string> private_paths;  // normalized; scope checks deny these
  // Persistent grants (ADR 0013): app-global, keyed by app id in the file and
  // by manifest window label for application. `grants_usable` means the
  // private directory exists and can be written, not that the file is valid.
  std::vector<grants::Entry> persisted;
  std::string grant_dir;
  std::string grant_app;
  bool grants_configured = false;
  bool grants_usable = false;
  std::function<void(const char *level, const std::string &message)> grant_log;
  // Window state (P5a): $APPDATA/window-state.json, page-writable.
  bool window_state_configured = false;
  bool window_state_usable = false;
  std::string window_state_dir;
  std::map<std::string, winstate::Entry> window_states;
  std::function<void(const char *level, const std::string &message)> window_state_log;
  std::string csp = Runtime::default_csp();
  std::string bridge;
  std::string init_extra;  // dev bridge, appended to the page bridge
  std::string invoke_adapter;
  std::string dev_origin;  // loopback dev server origin, dev runtimes only
  std::map<uint64_t, std::unique_ptr<WindowState>> windows;
  std::unordered_map<tureen_window *, uint64_t> by_pal;
  uint64_t next_window = 1;
  uint64_t next_stream = 1;
  // A quit that a guarded window vetoed; resume it after a later close.
  std::optional<int> pending_quit_code;
  Stats stats;
  std::map<uint64_t, std::unique_ptr<TimerArg>> timers;  // args of pending timers
  std::unique_ptr<TaskPool> pool;
  std::shared_ptr<std::atomic<size_t>> tasks = std::make_shared<std::atomic<size_t>>(0);

  // Every pool task goes through here so tasks_alive counts queued and
  // running work (tests wait for zero before tearing down).
  bool submit(std::function<void()> fn) {
    auto counter = tasks;
    counter->fetch_add(1);
    bool ok = pool->submit([counter, fn = std::move(fn)] {
      fn();
      counter->fetch_sub(1);
    });
    if (!ok) counter->fetch_sub(1);
    return ok;
  }

  // Session and persisted grants live in the policy as capabilities marked
  // `session`: they never grant a permission by themselves, only allow rules
  // for a permission that a static capability grants. Persisted entries apply
  // only to windows created from tureen.json windows[] with the same label,
  // and only when the static policy grants the entry's permission. Deny rules
  // still win.
  void rebuild_session_caps() {
    auto &caps = policy.capabilities;
    caps.erase(std::remove_if(caps.begin(), caps.end(), [](const policy::Capability &c) { return c.session; }),
               caps.end());
    for (const auto &kv : grants) {
      WindowState *w = window(kv.first);
      if (!w) continue;
      for (const SessionGrant &g : kv.second) {
        policy::Capability c;
        c.id = "session-grant-" + std::to_string(g.id);
        c.description = "picked by the user";
        c.session = true;
        c.windows = {w->label};
        c.permissions = {g.permission};
        auto &rules = c.scopes[g.scope];
        (g.tree ? rules.trees : rules.exact).push_back(g.value);
        caps.push_back(std::move(c));
      }
    }
    if (persisted.empty()) return;
    // Two decisions per window label are enough: one per permission.
    std::map<std::pair<std::string, std::string>, bool> granted;
    for (const auto &g : persisted) {
      for (const auto &kv : windows) {
        WindowState *w = kv.second.get();
        if (!w->from_manifest || w->label != g.label) continue;
        auto key = std::make_pair(g.label, g.permission);
        auto it = granted.find(key);
        if (it == granted.end()) {
          policy::Request req;
          req.window = w->label;
          req.origin = "tureen://app";
          req.platform = ops::platform_name(ops::current_platform());
          req.permission = g.permission;
          it = granted.emplace(key, policy::decide(policy, req).allowed).first;
        }
        if (!it->second) continue;
        policy::Capability c;
        c.id = "persisted-grant-" + std::to_string(g.id);
        c.description = "persisted user grant";
        c.session = true;
        c.windows = {w->label};
        c.permissions = {g.permission};
        auto &rules = c.scopes[g.scope];
        (g.tree ? rules.trees : rules.exact).push_back(g.value);
        caps.push_back(std::move(c));
      }
    }
  }

  WindowState *window(uint64_t id) {
    auto it = windows.find(id);
    return it == windows.end() ? nullptr : it->second.get();
  }
  WindowState *window(tureen_window *w) {
    auto it = by_pal.find(w);
    return it == by_pal.end() ? nullptr : window(it->second);
  }

  // Returns true when the window may close now. A guarded window gets one
  // lossless window.close-requested and stays open until it answers.
  bool close_gate(WindowState &w) {
    if (!w.close_guard) return true;
    if (!w.close_pending) {
      w.close_pending = true;
      rt->emit(w.id, "window.close-requested", json::Value::object(), true);
    }
    return false;
  }

  // ---- timers ----
  static void timer_fired(void *p) {
    auto *arg = static_cast<TimerArg *>(p);
    RuntimeImpl *im = arg->im;
    auto it = im->timers.find(arg->handle);
    if (it == im->timers.end()) return;
    std::unique_ptr<TimerArg> owned = std::move(it->second);
    im->timers.erase(it);
    im->on_timer(*owned);
  }
  uint64_t start_timer(uint32_t ms, TimerKind kind, uint64_t window_id, uint64_t key, std::string name = {}) {
    auto arg = std::make_unique<TimerArg>(TimerArg{this, kind, window_id, key, std::move(name)});
    uint64_t h = tureen_pal_timer_start(ms, &RuntimeImpl::timer_fired, arg.get());
    if (!h) return 0;
    arg->handle = h;
    timers.emplace(h, std::move(arg));
    return h;
  }
  void cancel_timer(uint64_t &h) {
    if (!h) return;
    tureen_pal_timer_cancel(h);
    timers.erase(h);
    h = 0;
  }
  void on_timer(const TimerArg &t) {
    WindowState *w = window(t.window_id);
    if (!w) return;
    switch (t.kind) {
      case TimerKind::CallTimeout: {
        auto it = w->calls.find(static_cast<int64_t>(t.key));
        if (it == w->calls.end()) return;
        auto c = it->second;
        c->timer = 0;
        c->request_cancel();
        stats.timed_out++;
        finish(c, Result::error(code::kTimeout, "timed out"));
        return;
      }
      case TimerKind::StreamIdle: {
        auto it = w->streams.find(t.key);
        if (it == w->streams.end()) return;
        it->second->idle_timer = 0;
        close_stream(*w, it->second, 408);
        return;
      }
      case TimerKind::EventFlush: {
        auto it = w->rates.find(t.name);
        if (it == w->rates.end()) return;
        EventRate &r = it->second;
        r.flush_timer = 0;
        r.window_start = tureen_pal_now_ns();
        r.count = 0;
        if (r.pending) {
          json::Value p = std::move(*r.pending);
          r.pending.reset();
          r.count = 1;
          post_event(*w, t.name, p);
        }
        return;
      }
      case TimerKind::WindowState: {
        w->state_timer = 0;
        rt->save_window_state(w->id);
        return;
      }
    }
  }

  // ---- calls ----
  void complete_trace(const std::shared_ptr<CallState> &c, const Result &r) {
    if (!c->trace || !dev_mode || !dev_trace) return;
    auto &v = *c->trace;
    if (r.code == code::kPermissionDenied && r.details.is_object()) {
      auto final = json::Value::object();
      for (const char *key : {"reason", "permission", "capability"})
        if (auto *field = r.details.get(key)) final.set(key, *field);
      final.set("allowed", json::Value::boolean(false));
      v.set("denial", std::move(final));
    }
    v.set("durationUs", json::Value::number((tureen_pal_now_ns() - c->started_ns) / 1000));
    v.set("result", json::Value::string(r.is_error() ? r.code : "ok"));
    dev_trace(std::move(v));
  }

  void finish(const std::shared_ptr<CallState> &c, Result r) {
    if (c->done) {
      stats.late_dropped++;
      return;
    }
    c->done = true;
    cancel_timer(c->timer);
    stats.calls_finished++;
    if (WindowState *w = window(c->window_id)) {
      auto it = w->calls.find(c->id);
      if (it != w->calls.end() && it->second == c) w->calls.erase(it);
    }
    json::Value id = json::Value::number(c->id);
    if (c->reply && r.kind == Result::Kind::Bytes)
      r = Result::error(code::kUnsupported, "operation returns bytes; call it with {binary: true}");
    complete_trace(c, r);
    if (c->reply) {
      reply_now(c->reply, result_envelope(&id, r));
      c->reply = nullptr;
    } else if (c->scheme) {
      if (r.kind == Result::Kind::Bytes) {
        tureen_pal_scheme_finish(c->scheme, 200, "application/octet-stream", "x-tureen-ok: 1\n",
                                 reinterpret_cast<const uint8_t *>(r.bytes.data()), r.bytes.size());
      } else {
        std::string s = result_envelope(&id, r);
        tureen_pal_scheme_finish(c->scheme, 200, "application/json", nullptr,
                                 reinterpret_cast<const uint8_t *>(s.data()), s.size());
      }
      c->scheme = nullptr;
    }
  }


  // Enforcement point (specs/security/SECURITY_MODEL.md#enforcement-point):
  // permission, then argument validation, then scopes, then the app hook.
  // The origin is fixed by handle_message and the scheme handler, which only
  // accept the app origin (and, in dev runtimes, the loopback dev server
  // origin that stands in for it); it never comes from the message.
  std::optional<Result> check_call(const WindowState &w, const std::string &name, const json::Value &args,
                                   json::Value *trace) {
    const ops::OpSpec *spec = ops::find(name);
    if (spec) {
      if (!(spec->platforms & ops::current_platform()))
        return Result::error(code::kUnsupported, name + " is not available on this platform");
      policy::Request req;
      req.window = w.label;
      req.origin = "tureen://app";
      req.platform = ops::platform_name(ops::current_platform());
      req.permission = spec->permission;
      policy::Decision d = policy::decide(policy, req);  // permission only
      auto record = [&] {
        if (!trace) return;
        auto decision = d.to_json(false);
        decision.set("capability", json::Value::string(d.capability));
        // Session rules can contain a picked file name; never serialize it.
        if (spec->scope.name) decision.set("scope", json::Value::string(spec->scope.name));
        if (!d.rule.empty())
          decision.set("rule", json::Value::string(d.capability.rfind("session-grant-", 0) == 0 ? "[redacted]" : d.rule));
        trace->set("decision", std::move(decision));
      };
      if (d.allowed) {
        if (auto err = ops::validate(*spec->params, args)) {
          record();
          stats.invalid++;
          return Result::error(code::kInvalidArgument, *err);
        }
        if (spec->scope.name) {
          req.scope = &spec->scope;
          req.args = &args;
          // Window operations without a label act on the calling window.
          if (std::strcmp(spec->scope.name, "window") == 0) req.scope_default = w.label;
          d = policy::decide(policy, req);
        }
      }
      record();
      if (!d.allowed) {
        stats.denied++;
        std::string msg = "permission \"" + d.permission + "\" denied (" + d.reason + ")";
        if (dev_mode && !d.trace.empty()) msg += ": " + d.trace.back();
        return Result::error(code::kPermissionDenied, msg, d.to_json(dev_mode));
      }
    }
    if (trace && !spec) {
      auto d = json::Value::object();
      d.set("allowed", json::Value::boolean(true));
      d.set("reason", json::Value::string("no-op-permission"));
      trace->set("decision", std::move(d));
    }
    if (!authorize(w.id, name)) {
      if (trace) trace->set("authorizer", json::Value::string("denied"));
      stats.denied++;
      return Result::error(code::kPermissionDenied, "operation not allowed for this window");
    }
    return std::nullopt;
  }

  void dispatch_call(WindowState &w, const Envelope &e, std::shared_ptr<CallState> c, const char *origin) {
    c->id = *e.id->as_int();
    c->window_id = w.id;
    if (dev_mode && dev_trace) {
      c->started_ns = tureen_pal_now_ns();
      c->trace = std::make_unique<json::Value>(json::Value::object());
      auto &v = *c->trace;
      v.set("kind", json::Value::string("ipc"));
      v.set("window", json::Value::string(w.label));
      v.set("origin", json::Value::string(origin));
      v.set("id", json::Value::number(c->id));
      v.set("operation", json::Value::string(e.op));
      v.set("args", json::Value::string("[redacted]"));
    }
    stats.calls_started++;
    const char *reject_code = nullptr;
    const char *reject_msg = nullptr;
    if (w.calls.count(c->id)) {
      reject_code = code::kInvalidArgument;
      reject_msg = "id already in flight";
      stats.invalid++;
    } else if (w.calls.size() >= lim.inflight_calls) {
      reject_code = code::kLimit;
      reject_msg = "too many calls in flight";
      stats.limit_rejects++;
    } else if (!ops.count(e.op)) {
      reject_code = code::kUnsupported;
      reject_msg = "unknown operation";
    }
    if (reject_code) {
      // Rejected calls never enter the table, so a duplicate id cannot
      // disturb the call already in flight.
      finish(c, Result::error(reject_code, reject_msg));
      return;
    }
    c->args = e.args ? *e.args : json::Value::object();
    if (auto denied = check_call(w, e.op, c->args, c->trace.get())) {
      finish(c, std::move(*denied));
      return;
    }
    const OpEntry &op = ops[e.op];
    w.calls.emplace(c->id, c);
    uint32_t timeout = op.opts.timeout_ms ? op.opts.timeout_ms : lim.default_timeout_ms;
    if (e.timeout_ms) timeout = static_cast<uint32_t>(std::min<int64_t>(*e.timeout_ms, lim.max_timeout_ms));
    c->timer = start_timer(timeout, TimerKind::CallTimeout, w.id, static_cast<uint64_t>(c->id));

    Responder responder;
    responder.call_ = c;
    responder.im_ = this;
    responder.lifetime_ = lifetime;
    if (op.opts.blocking) {
      Handler handler = op.handler;
      uint64_t wid = w.id;
      bool ok = submit([c, responder, handler, wid] {
        if (c->cancel->load(std::memory_order_acquire)) return;
        Request req{c->args, c->body, wid, CancelToken(c->cancel), responder};
        handler(req);
      });
      if (!ok) {
        stats.limit_rejects++;
        finish(c, Result::error(code::kLimit, "task queue full"));
      }
      return;
    }
    Request req{c->args, c->body, w.id, CancelToken(c->cancel), responder};
    op.handler(req);
  }

  // ---- events ----
  void trace_event(const WindowState &w, std::string_view name, const char *direction) {
    if (!dev_mode || !dev_trace || name == "tureen-dev") return;
    auto v = json::Value::object();
    v.set("kind", json::Value::string("event"));
    v.set("window", json::Value::string(w.label));
    v.set("name", json::Value::string(std::string(name)));
    v.set("direction", json::Value::string(direction));
    dev_trace(std::move(v));
  }

  void post_event(WindowState &w, std::string_view name, const json::Value &payload) {
    trace_event(w, name, "to-page");
    std::string o = "{\"k\":\"event\",\"name\":";
    json::write_string(o, name);
    o += ",\"payload\":";
    json::write(o, payload);
    o.push_back('}');
    stats.events_sent++;
    tureen_pal_webview_post(w.pal, reinterpret_cast<const uint8_t *>(o.data()), o.size());
  }

  void emit_one(WindowState &w, std::string_view name, const json::Value &payload, bool lossless) {
    if (!w.pal) return;
    if (lossless) {
      post_event(w, name, payload);
      return;
    }
    EventRate &r = w.rates[std::string(name)];
    int64_t now = tureen_pal_now_ns();
    if (now - r.window_start >= 1000000000LL) {
      r.window_start = now;
      r.count = 0;
    }
    if (r.count < lim.event_rate && !r.pending) {
      r.count++;
      post_event(w, name, payload);
      return;
    }
    if (r.pending) stats.events_coalesced++;
    r.pending = payload;
    if (!r.flush_timer) {
      int64_t left_ms = (1000000000LL - (now - r.window_start)) / 1000000 + 1;
      r.flush_timer = start_timer(static_cast<uint32_t>(std::max<int64_t>(1, left_ms)), TimerKind::EventFlush, w.id,
                                  0, std::string(name));
    }
  }

  // ---- streams ----
  void close_stream(WindowState &w, const std::shared_ptr<StreamState> &s, int fail_status) {
    if (s->closed) return;
    s->closed = true;
    s->cancel->store(true, std::memory_order_release);
    cancel_timer(s->idle_timer);
    for (auto &kv : s->waiting) tureen_pal_scheme_fail(kv.second, fail_status ? fail_status : 410, "stream closed");
    s->waiting.clear();
    s->ready.clear();
    w.streams.erase(s->id);
    stats.streams_closed++;
  }

  void serve_chunk(WindowState &w, const std::shared_ptr<StreamState> &s, uint64_t seq,
                   tureen_scheme_request *req) {
    auto it = s->ready.find(seq);
    if (it == s->ready.end()) {
      if (s->finished && seq >= s->next_seq) {
        tureen_pal_scheme_fail(req, 404, "past the end of the stream");
        return;
      }
      if (seq < s->next_seq || s->waiting.count(seq)) {
        tureen_pal_scheme_fail(req, 409, "chunk already requested");
        return;
      }
      s->waiting[seq] = req;
      pump(w, s);
      return;
    }
    Chunk c = std::move(it->second);
    s->ready.erase(it);
    tureen_pal_scheme_finish(req, 200, s->mime.empty() ? "application/octet-stream" : s->mime.c_str(),
                             c.last ? "x-tureen-last: 1\n" : "x-tureen-last: 0\n",
                             reinterpret_cast<const uint8_t *>(c.data.data()), c.data.size());
    if (c.last) close_stream(w, s, 0);
  }

  void pump(WindowState &w, const std::shared_ptr<StreamState> &s) {
    if (s->producing || s->finished || s->closed) return;
    if (s->next_seq >= s->acked + lim.stream_window) return;  // no credit
    s->producing = true;
    size_t max = lim.stream_chunk;
    uint64_t wid = w.id;
    RuntimeImpl *im = this;
    bool ok = submit([im, s, max, wid] {
      struct Produced {
        RuntimeImpl *im;
        std::shared_ptr<StreamState> s;
        uint64_t wid;
        bool ok;
        Chunk chunk;
      };
      auto *p = new Produced{im, s, wid, false, {}};
      CancelToken token(s->cancel);
      if (!token.cancelled()) {
        p->ok = s->producer(p->chunk.data, max, p->chunk.last, token);
        if (p->chunk.data.size() > max) p->ok = false;
      }
      if (tureen_pal_post_main([](void *arg) {
            std::unique_ptr<Produced> p(static_cast<Produced *>(arg));
            if (p->s->cancel->load()) return;
            p->im->produced(p->wid, p->s, p->ok, std::move(p->chunk));
          },
                               p) != TUREEN_OK)
        delete p;
    });
    if (!ok) {
      s->producing = false;
      close_stream(w, s, 503);
    }
  }

  void produced(uint64_t wid, const std::shared_ptr<StreamState> &s, bool ok, Chunk chunk) {
    s->producing = false;
    WindowState *w = window(wid);
    if (!w || s->closed) return;
    if (!ok) {
      close_stream(*w, s, 500);
      return;
    }
    uint64_t seq = s->next_seq++;
    if (chunk.last) s->finished = true;
    auto wit = s->waiting.find(seq);
    if (wit != s->waiting.end()) {
      tureen_scheme_request *req = wit->second;
      s->waiting.erase(wit);
      s->ready.emplace(seq, std::move(chunk));
      serve_chunk(*w, s, seq, req);
      if (s->closed) return;
    } else {
      s->ready.emplace(seq, std::move(chunk));
    }
    if (s->finished) {
      // Requests beyond the end can never be served.
      for (auto it = s->waiting.begin(); it != s->waiting.end();) {
        tureen_pal_scheme_fail(it->second, 404, "past the end of the stream");
        it = s->waiting.erase(it);
      }
      return;
    }
    pump(*w, s);
  }

  // ---- scheme ----
  void scheme_stream(WindowState &w, tureen_scheme_request *req, std::string_view rest, const std::string &query) {
    // rest: "<sid>/<seq>"
    size_t slash = rest.find('/');
    auto parse_u64 = [](std::string_view t, uint64_t &n) {
      if (t.empty() || t.size() > 15) return false;
      n = 0;
      for (char c : t) {
        if (c < '0' || c > '9') return false;
        n = n * 10 + static_cast<uint64_t>(c - '0');
      }
      return true;
    };
    uint64_t sid = 0, seq = 0, ack = 0;
    if (slash == std::string_view::npos || !parse_u64(rest.substr(0, slash), sid)) {
      tureen_pal_scheme_fail(req, 400, "bad stream request");
      return;
    }
    if (rest.substr(slash + 1) == "close") {
      // The page cancelled its ReadableStream.
      auto it = w.streams.find(sid);
      if (it != w.streams.end()) close_stream(w, it->second, 410);
      tureen_pal_scheme_finish(req, 204, "text/plain", nullptr, nullptr, 0);
      return;
    }
    auto ack_s = query_param(query, "ack");
    if (!ack_s || !parse_u64(*ack_s, ack) || !parse_u64(rest.substr(slash + 1), seq)) {
      tureen_pal_scheme_fail(req, 400, "bad stream request");
      return;
    }
    auto it = w.streams.find(sid);
    if (it == w.streams.end()) {
      tureen_pal_scheme_fail(req, 404, "no such stream");
      return;
    }
    auto s = it->second;
    if (dev_mode && dev_trace) {
      auto v = json::Value::object();
      v.set("kind", json::Value::string("credit"));
      v.set("window", json::Value::string(w.label));
      v.set("stream", json::Value::number(sid));
      v.set("chunk", json::Value::number(seq));
      v.set("ack", json::Value::number(ack));
      v.set("windowSize", json::Value::number(lim.stream_window));
      dev_trace(std::move(v));
    }
    if (ack > s->next_seq || ack > seq || seq >= ack + lim.stream_window) {
      stats.credit_violations++;
      tureen_pal_scheme_fail(req, 429, "E_LIMIT credit");
      return;
    }
    if (ack > s->acked) {
      s->acked = ack;
      s->ready.erase(s->ready.begin(), s->ready.lower_bound(s->acked));
    }
    cancel_timer(s->idle_timer);
    s->idle_timer = start_timer(lim.stream_idle_ms, TimerKind::StreamIdle, w.id, s->id);
    serve_chunk(w, s, seq, req);
    if (!s->closed) pump(w, s);  // the new ack may have opened credit
  }

  void scheme_call(WindowState &w, tureen_scheme_request *req, const std::string &query) {
    const char *method = tureen_pal_scheme_method(req);
    if (!method || std::strcmp(method, "POST") != 0) {
      tureen_pal_scheme_fail(req, 405, "POST only");
      return;
    }
    auto env = query_param(query, "env");
    auto fail_json = [&](const json::Value *id, const char *c, const char *m) {
      std::string s = result_envelope(id, Result::error(c, m));
      tureen_pal_scheme_finish(req, 200, "application/json", nullptr, reinterpret_cast<const uint8_t *>(s.data()),
                               s.size());
    };
    if (!env) {
      stats.invalid++;
      fail_json(nullptr, code::kInvalidArgument, "missing envelope");
      return;
    }
    json::Limits jl;
    jl.max_bytes = lim.message_bytes;
    jl.max_depth = lim.json_depth;
    auto parsed = json::parse(*env, jl);
    Envelope e;
    if (!parsed.ok() || !decode_envelope(parsed.value, e) || e.kind != "call") {
      stats.invalid++;
      fail_json(e.id, code::kInvalidArgument, "malformed call");
      return;
    }
    const uint8_t *data = nullptr;
    size_t len = 0;
    tureen_status bs = tureen_pal_scheme_body(req, &data, &len);
    if (bs == TUREEN_UNSUPPORTED) {
      fail_json(e.id, code::kUnsupported, "request bodies are not available on this engine");
      return;
    }
    if (len > lim.binary_bytes) {
      stats.limit_rejects++;
      fail_json(e.id, code::kLimit, "body too large");
      return;
    }
    auto c = std::make_shared<CallState>();
    c->scheme = req;
    if (len) c->body.assign(reinterpret_cast<const char *>(data), len);
    dispatch_call(w, e, std::move(c), "tureen://app");
  }

  void scheme_asset(tureen_scheme_request *req, const std::string &path) {
    const char *method = tureen_pal_scheme_method(req);
    if (method && std::strcmp(method, "GET") != 0 && std::strcmp(method, "HEAD") != 0) {
      tureen_pal_scheme_fail(req, 405, "GET only");
      return;
    }
    auto norm = normalize_asset_path(path);
    if (!norm || !assets) {
      tureen_pal_scheme_fail(req, 404, "not found");
      return;
    }
    auto f = assets(*norm);
    if (!f) {
      tureen_pal_scheme_fail(req, 404, "not found");
      return;
    }
    // COOP and COEP isolate the app from other browsing contexts; engines
    // that honor them also restore fine-grained timers (crossOriginIsolated).
    std::string headers = "Content-Security-Policy: " + csp +
                          "\nX-Content-Type-Options: nosniff\nCross-Origin-Opener-Policy: same-origin"
                          "\nCross-Origin-Embedder-Policy: require-corp\n";
    std::string mime = f->mime.empty() ? std::string(mime_for_path(*norm)) : std::string(f->mime);
    tureen_pal_scheme_finish(req, 200, mime.c_str(), headers.c_str(),
                             reinterpret_cast<const uint8_t *>(f->data.data()), f->data.size());
  }

  // Serves one local file from GET or HEAD. Authorization is the window's
  // fs:read scope for both the requested and the resolved path; the file is
  // opened handle-relative with O_NOFOLLOW after resolution.
  void scheme_file(WindowState &w, tureen_scheme_request *req, const std::string &query) {
    const char *method = tureen_pal_scheme_method(req);
    if (!method || (std::strcmp(method, "GET") != 0 && std::strcmp(method, "HEAD") != 0)) {
      tureen_pal_scheme_fail(req, 405, "GET and HEAD only");
      return;
    }
    auto raw = query_param(query, "path");
    if (!raw || raw->empty() || raw->find('\0') != std::string::npos) {
      tureen_pal_scheme_fail(req, 400, "missing or invalid path");
      return;
    }
    policy::Decision d = rt->check_scope(w.id, "fs:read", "fs", "path", *raw);
    if (!d.allowed) {
      stats.denied++;
      tureen_pal_scheme_fail(req, 403, "E_PERMISSION_DENIED");
      return;
    }
    auto canonical = asset::canonical_path(*raw);
    if (!canonical) {
      tureen_pal_scheme_fail(req, 404, "not found");
      return;
    }
    if (*canonical != *raw) {
      d = rt->check_scope(w.id, "fs:read", "fs", "path", *canonical);
      if (!d.allowed) {
        stats.denied++;
        tureen_pal_scheme_fail(req, 403, "E_PERMISSION_DENIED");
        return;
      }
    }
    auto file = std::make_unique<asset::LocalFile>();
    int err = file->open(*canonical);
    if (err) {
      int status = asset::open_status(err);
      tureen_pal_scheme_fail(req, status, status == 403 ? "E_PERMISSION_DENIED" : "not found");
      return;
    }
    const uint64_t size = file->size();
    const bool head = std::strcmp(method, "HEAD") == 0;
    const char *range_header = tureen_pal_scheme_header(req, "Range");
    const asset::Plan plan =
        asset::plan(size, range_header ? std::string_view(range_header) : std::string_view());

    std::string headers = "Accept-Ranges: bytes\nCache-Control: no-store\nX-Content-Type-Options: nosniff\n";
    // A dev page is on http://127.0.0.1, cross-origin to tureen://app. Let
    // its no-cors image loads through without weakening production.
    headers += dev_mode && !dev_origin.empty() ? "Cross-Origin-Resource-Policy: cross-origin\n"
                                               : "Cross-Origin-Resource-Policy: same-origin\n";
    const std::string mime = mime_for_path(*canonical);
    const std::string slice = asset::slice_headers(plan, size);
    auto send = [&](int status, const std::string &body) {
      tureen_pal_scheme_finish(req, status, mime.c_str(), (headers + slice).c_str(),
                               reinterpret_cast<const uint8_t *>(body.data()), body.size());
    };
    if (plan.status == 416 || head) {
      send(plan.status, "");
      return;
    }
    if (plan.length > asset::kMaxBody) {
      auto *stream = new AssetStream;
      stream->file = std::move(file);
      stream->base = plan.start;
      stream->length = plan.length;
      tureen_pal_scheme_finish_stream(req, plan.status, mime.c_str(), (headers + slice).c_str(), plan.length,
                                      asset_stream_read, stream, asset_stream_release);
      return;
    }
    std::string body;
    if (!file->read(plan.start, static_cast<size_t>(plan.length), body)) {
      tureen_pal_scheme_fail(req, 500, "read failed");
      return;
    }
    send(plan.status, body);
  }
};

// ---- Responder -------------------------------------------------------------------------

void Responder::respond(Result r) const {
  if (!call_ || !im_ || lifetime_.expired()) return;
  if (on_main_thread()) return im_->finish(call_, std::move(r));
  Runtime::post_main([self = *this, r = std::move(r)]() mutable {
    if (!self.lifetime_.expired()) self.im_->finish(self.call_, std::move(r));
  });
}
bool Responder::cancelled() const {
  return call_ && (lifetime_.expired() || call_->cancel->load(std::memory_order_acquire));
}
void Responder::on_cancel(std::function<void()> fn) const {
  if (!call_ || cancelled()) return;
  call_->on_cancel = std::move(fn);
}

// ---- Runtime --------------------------------------------------------------------------

Runtime::Runtime(Limits limits) : limits_(limits), impl_(std::make_unique<RuntimeImpl>()) {
  impl_->rt = this;
  impl_->lim = limits_;
  impl_->bridge.assign(reinterpret_cast<const char *>(tureen_bridge_js), tureen_bridge_js_len);
  impl_->authorize = [](uint64_t, std::string_view) { return true; };
  impl_->last_window_closed = [this] { quit(impl_->pending_quit_code.value_or(0)); };
  impl_->pool = std::make_unique<TaskPool>(limits_.pool_threads, limits_.pool_queue);
}

Runtime::~Runtime() {
  impl_->lifetime.reset();
  for (auto &w : impl_->windows) {
    for (auto &c : w.second->calls) c.second->request_cancel();
    for (auto &s : w.second->streams) s.second->cancel->store(true);
  }
  for (const auto &t : impl_->timers) tureen_pal_timer_cancel(t.first);
  impl_->pool.reset();
}
std::weak_ptr<void> Runtime::lifetime() const { return impl_->lifetime; }

void Runtime::register_op(std::string name, OpOptions opts, Handler h) {
  impl_->ops[std::move(name)] = OpEntry{opts, std::move(h)};
}
std::vector<std::string> Runtime::registered_modules() const {
  std::vector<std::string> names;
  for (const auto &op : impl_->ops) names.push_back(op.first.substr(0, op.first.find('.')));
  std::sort(names.begin(), names.end());
  names.erase(std::unique(names.begin(), names.end()), names.end());
  return names;
}
void Runtime::set_assets(AssetLookup lookup) { impl_->assets = std::move(lookup); }
void Runtime::set_authorizer(Authorizer a) { impl_->authorize = std::move(a); }
void Runtime::set_policy(policy::Policy p) {
  impl_->policy = std::move(p);
  impl_->rebuild_session_caps();  // grants survive a policy reload (dev mode)
}
const policy::Policy &Runtime::policy() const { return impl_->policy; }
void Runtime::set_dev_mode(bool on) { impl_->dev_mode = on; }
void Runtime::set_dev_trace(std::function<void(json::Value)> observer) { impl_->dev_trace = std::move(observer); }
void Runtime::set_csp(std::string csp) { impl_->csp = std::move(csp); }
void Runtime::on_event(std::string name, std::function<void(uint64_t, const json::Value &)> fn) {
  impl_->listeners[std::move(name)].push_back(std::move(fn));
}
void Runtime::on_last_window_closed(std::function<void()> fn) { impl_->last_window_closed = std::move(fn); }

void Runtime::on_window_closed(std::function<void(uint64_t)> fn) { impl_->window_closed.push_back(std::move(fn)); }
void Runtime::on_document_changed(std::function<void(uint64_t)> fn) {
  impl_->document_changed.push_back(std::move(fn));
}
void Runtime::on_window_geometry_changed(std::function<void(uint64_t)> fn) {
  impl_->geometry_changed.push_back(std::move(fn));
}
void Runtime::set_surface_manager(std::shared_ptr<SurfaceManager> manager) {
  impl_->surface_manager = std::move(manager);
}
SurfaceManager *Runtime::surface_manager() const { return impl_->surface_manager.get(); }

void Runtime::add_private_path(std::string path) {
  auto normalized = policy::normalize_scope_path(path);
  if (!normalized) return;
  auto &paths = impl_->private_paths;
  if (std::find(paths.begin(), paths.end(), *normalized) == paths.end()) paths.push_back(std::move(*normalized));
}

policy::Decision Runtime::check_scope(uint64_t window_id, std::string_view permission, const char *scope,
                                      const char *kind, std::string_view value, bool subtree) const {
  WindowState *w = impl_->window(window_id);
  if (!w) {
    policy::Decision d;
    d.permission = std::string(permission);
    d.reason = policy::reason::kNoCapability;
    d.trace.push_back("denied: the window is gone");
    return d;
  }
  // Runtime-private state is outside every page's reach, even when an allow
  // rule would match it. Compare the normalized value lexically; modules
  // resolve symlinks before they call here.
  if (std::strcmp(kind, "path") == 0 && !impl_->private_paths.empty()) {
    auto normalized = policy::normalize_scope_path(value);
    if (normalized) {
      bool ci = impl_->policy.case_insensitive_paths;
      auto fold = [ci](char c) {
        return ci ? static_cast<char>(std::tolower(static_cast<unsigned char>(c))) : c;
      };
      for (const auto &base : impl_->private_paths) {
        auto under = [&](const std::string &path, const std::string &parent) {
          if (parent == "/") return true;
          if (path.size() < parent.size()) return false;
          for (size_t i = 0; i < parent.size(); i++)
            if (fold(path[i]) != fold(parent[i])) return false;
          return path.size() == parent.size() || path[parent.size()] == '/';
        };
        // A value inside the private tree is denied. A subtree check on an
        // ancestor (for example fs.remove of $APPDATA recursively) is denied
        // too: it would remove or replace the runtime's own state.
        if (!under(*normalized, base) && !(subtree && under(base, *normalized))) continue;
        policy::Decision d;
        d.permission = std::string(permission);
        d.reason = policy::reason::kReservedPath;
        d.value = *normalized;
        d.trace.push_back("denied: \"" + *normalized + "\" is runtime-private");
        return d;
      }
    }
  }
  ops::ScopeSpec spec;
  spec.name = scope;
  spec.kind = kind;
  spec.param = "value";
  spec.required = std::strcmp(kind, "value") != 0;
  json::Value args = json::Value::object();
  args.set("value", json::Value::string(std::string(value)));
  policy::Request req;
  req.window = w->label;
  req.origin = "tureen://app";
  req.platform = ops::platform_name(ops::current_platform());
  req.permission = permission;
  req.scope = &spec;
  req.args = &args;
  req.subtree = subtree;
  return policy::decide(impl_->policy, req);
}

Result Runtime::denied(const policy::Decision &d) const {
  std::string msg = "permission \"" + d.permission + "\" denied (" + d.reason + ")";
  if (impl_->dev_mode && !d.trace.empty()) msg += ": " + d.trace.back();
  return Result::error(code::kPermissionDenied, msg, d.to_json(impl_->dev_mode));
}

uint64_t Runtime::add_session_grant(uint64_t window_id, std::string permission, std::string scope, std::string value,
                                    bool tree) {
  if (!impl_->window(window_id)) return 0;
  SessionGrant g;
  g.id = impl_->next_grant++;
  g.permission = std::move(permission);
  g.scope = std::move(scope);
  g.value = std::move(value);
  g.tree = tree;
  g.added_at = std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::system_clock::now().time_since_epoch())
                   .count();
  auto &list = impl_->grants[window_id];
  if (list.size() >= 1024) list.erase(list.begin());  // bounded; the oldest goes first
  list.push_back(g);
  impl_->rebuild_session_caps();
  return g.id;
}

bool Runtime::revoke_session_grant(uint64_t window_id, uint64_t grant_id) {
  auto it = impl_->grants.find(window_id);
  if (it == impl_->grants.end()) return false;
  auto &v = it->second;
  auto g = std::find_if(v.begin(), v.end(), [&](const SessionGrant &x) { return x.id == grant_id; });
  if (g == v.end()) return false;
  v.erase(g);
  impl_->rebuild_session_caps();
  return true;
}

std::vector<SessionGrant> Runtime::session_grants(uint64_t window_id) const {
  auto it = impl_->grants.find(window_id);
  return it == impl_->grants.end() ? std::vector<SessionGrant>{} : it->second;
}

namespace {

int64_t now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
      .count();
}

// Creates the runtime-private directory and returns its canonical path. A
// symlink at the path is refused: the runtime must own a real directory. The
// mode is best effort here; save_file enforces 0700 again before writing.
bool make_private_dir(const std::string &dir, std::string &canonical) {
  std::error_code ec;
  std::filesystem::create_directories(std::filesystem::u8path(dir), ec);
  if (ec) return false;
  auto status = std::filesystem::symlink_status(std::filesystem::u8path(dir), ec);
  if (ec || !std::filesystem::is_directory(status)) return false;
#if !defined(_WIN32)
  ::chmod(dir.c_str(), 0700);
#else
  std::filesystem::permissions(std::filesystem::u8path(dir), std::filesystem::perms::owner_all,
                               std::filesystem::perm_options::replace, ec);
#endif
  auto real = std::filesystem::weakly_canonical(std::filesystem::u8path(dir), ec);
  canonical = ec ? dir : real.u8string();
  return true;
}

// A stable id in [1, 2^53-1], skipping ids already in use. The counter only
// wraps after a tampered file claims the maximum id.
uint64_t allocate_grant_id(RuntimeImpl &im) {
  auto used = [&](uint64_t id) {
    for (const auto &kv : im.grants)
      for (const auto &g : kv.second)
        if (g.id == id) return true;
    for (const auto &g : im.persisted)
      if (g.id == id) return true;
    return false;
  };
  uint64_t id = im.next_grant;
  if (id < 1 || id > static_cast<uint64_t>(grants::kMaxNumber)) id = 1;
  while (used(id)) id = id >= static_cast<uint64_t>(grants::kMaxNumber) ? 1 : id + 1;
  im.next_grant = id >= static_cast<uint64_t>(grants::kMaxNumber) ? 1 : id + 1;
  return id;
}

}  // namespace

void Runtime::configure_grant_store(std::string app_data_dir, std::string app_id,
                                    std::function<void(const char *level, const std::string &message)> log) {
  RuntimeImpl &im = *impl_;
  if (im.grants_configured) return;
  im.grants_configured = true;
  im.grant_log = std::move(log);
  im.grant_app = std::move(app_id);
  auto say = [&im](const char *level, const std::string &message) {
    if (im.grant_log) im.grant_log(level, message);
  };
  if (app_data_dir.empty()) {
    say("warn", "persisted grants disabled: the platform reports no app data directory");
    return;
  }
  std::string lexical = (std::filesystem::u8path(app_data_dir) / ".tureen").u8string();
  // Register the lexical path even when the directory cannot be created, so
  // the page cannot create or replace it through an allowed $APPDATA scope.
  add_private_path(lexical);
  std::string canonical;
  if (!make_private_dir(lexical, canonical)) {
    say("warn", "persisted grants disabled: the private directory is unavailable");
    return;
  }
  add_private_path(canonical);
  im.grant_dir = canonical;
  im.grants_usable = true;
  std::vector<grants::Entry> entries;
  std::string why;
  int e = grants::load_file(canonical, im.grant_app, entries, why);
  if (e == ENOENT) return;
  if (e != 0) {
    say("warn", "ignoring the grants file: " + why);
    return;
  }
  im.persisted = std::move(entries);
  uint64_t max_id = 0;
  for (const auto &g : im.persisted) max_id = std::max(max_id, g.id);
  if (max_id >= im.next_grant) im.next_grant = max_id + 1;
  // Normally no window exists yet; rebuilding here also keeps a host that
  // configures the store late consistent.
  im.rebuild_session_caps();
}

void Runtime::configure_window_state(std::string app_data_dir,
                                     std::function<void(const char *level, const std::string &message)> log) {
  RuntimeImpl &im = *impl_;
  if (im.window_state_configured) return;
  im.window_state_configured = true;
  im.window_state_log = std::move(log);
  auto say = [&im](const char *level, const std::string &message) {
    if (im.window_state_log) im.window_state_log(level, message);
  };
  if (app_data_dir.empty()) {
    say("warn", "window state disabled: the platform reports no app data directory");
    return;
  }
  im.window_state_dir = app_data_dir;
  std::vector<std::string> ignored;
  std::string why;
  int e = winstate::load_file(im.window_state_dir, im.window_states, ignored, why);
  if (e != 0 && e != ENOENT) {
    // The file is damaged, oversized or from another version: ignore it as a
    // whole, as with the grants file. A later save rewrites it.
    say("warn", "ignoring the window state file: " + why);
    im.window_states.clear();
  }
  for (const auto &line : ignored) say("warn", "ignoring window state entry " + line);
  im.window_state_usable = true;
}

namespace {

enum class StateRead { Ok, NoNormalGeometry, Unsupported, OutOfRange };

// Reads a stateful window's geometry into `e`. A maximized window keeps the
// last normal geometry so the restored size is not the full-screen size.
StateRead read_window_state(WindowState &w, winstate::Entry &e) {
  int fullscreen = 0;
  // A fullscreen window's frame is the screen, not the geometry to restore.
  if (tureen_pal_window_get_fullscreen(w.pal, &fullscreen) == TUREEN_OK && fullscreen && w.normal_valid) {
    e = w.normal;
    e.maximized = false;
    return StateRead::Ok;
  }
  int maximized = 0;
  // AppKit also reports isZoomed for a window that merely fills the visible
  // frame (Fill), and Tauri's native getter behaves the same. The saved
  // normal geometry keeps the restore coherent either way.
  if (tureen_pal_window_get_maximized(w.pal, &maximized) != TUREEN_OK) return StateRead::Unsupported;
  if (maximized) {
    if (!w.normal_valid) return StateRead::NoNormalGeometry;
    e = w.normal;
    e.maximized = true;
    return StateRead::Ok;
  }
  int x = 0, y = 0, width = 0, height = 0;
  if (tureen_pal_window_get_position(w.pal, &x, &y) != TUREEN_OK ||
      tureen_pal_window_get_size(w.pal, &width, &height) != TUREEN_OK)
    return StateRead::Unsupported;
  if (width < winstate::kMinSize || width > winstate::kMaxSize || height < winstate::kMinSize ||
      height > winstate::kMaxSize || x < -winstate::kMaxCoordinate || x > winstate::kMaxCoordinate ||
      y < -winstate::kMaxCoordinate || y > winstate::kMaxCoordinate)
    return StateRead::OutOfRange;
  e = winstate::Entry{};
  e.geometry = true;
  e.x = x;
  e.y = y;
  e.width = width;
  e.height = height;
  w.normal = e;
  w.normal_valid = true;
  return StateRead::Ok;
}

}  // namespace

void Runtime::save_window_state(uint64_t window_id) {
  RuntimeImpl &im = *impl_;
  WindowState *w = im.window(window_id);
  if (!w || !w->persist_state || !im.window_state_usable) return;
  im.cancel_timer(w->state_timer);
  auto say = [&im](const char *level, const std::string &message) {
    if (im.window_state_log) im.window_state_log(level, message);
  };
  winstate::Entry e;
  switch (read_window_state(*w, e)) {
    case StateRead::NoNormalGeometry:
      say("warn", "window state for \"" + w->label + "\" not saved: no normal geometry");
      return;
    case StateRead::Unsupported:
      say("warn", "window state for \"" + w->label + "\" not saved: the platform reports no geometry");
      return;
    case StateRead::OutOfRange:
      say("warn", "window state for \"" + w->label + "\" not saved: the geometry is out of range");
      return;
    case StateRead::Ok: break;
  }
  e.visible = w->visible;
  int fullscreen = 0;
  if (tureen_pal_window_get_fullscreen(w->pal, &fullscreen) == TUREEN_OK) e.fullscreen = fullscreen != 0;
  int decorations = 0;
  if (tureen_pal_window_get_decorations(w->pal, &decorations) == TUREEN_OK) e.decorations = decorations != 0;
  im.window_states[w->label] = e;
  if (winstate::save_file(im.window_state_dir, im.window_states) != 0)
    say("warn", "cannot write the window state file");
}

void Runtime::save_all_window_states() {
  RuntimeImpl &im = *impl_;
  if (!im.window_state_usable) return;
  bool changed = false;
  for (auto &kv : im.windows) {
    WindowState &w = *kv.second;
    if (!w.persist_state) continue;
    im.cancel_timer(w.state_timer);
    winstate::Entry e;
    if (read_window_state(w, e) != StateRead::Ok) continue;
    e.visible = w.visible;
    int fullscreen = 0;
    if (tureen_pal_window_get_fullscreen(w.pal, &fullscreen) == TUREEN_OK) e.fullscreen = fullscreen != 0;
    int decorations = 0;
    if (tureen_pal_window_get_decorations(w.pal, &decorations) == TUREEN_OK) e.decorations = decorations != 0;
    im.window_states[w.label] = e;
    changed = true;
  }
  if (!changed) return;
  if (winstate::save_file(im.window_state_dir, im.window_states) != 0 && im.window_state_log)
    im.window_state_log("warn", "cannot write the window state file");
}

uint64_t Runtime::add_persisted_grant(uint64_t window_id, std::string permission, std::string value, bool tree) {
  RuntimeImpl &im = *impl_;
  auto say = [&im](const char *level, const std::string &message) {
    if (im.grant_log) im.grant_log(level, message);
  };
  WindowState *w = im.window(window_id);
  if (!w || !w->from_manifest) {
    say("info", "persisted grants need a window created from tureen.json windows[]; using a session grant");
    return 0;
  }
  if (permission != "fs:read" && permission != "fs:write") return 0;
  auto normalized = policy::normalize_scope_path(value);
  if (!normalized) {
    say("warn", "a persisted grant needs an absolute path");
    return 0;
  }
  if (!im.grants_usable) {
    say("warn", "a persisted grant was not stored: the private store is unavailable");
    return 0;
  }
  int64_t added = now_ms();
  auto next = im.persisted;
  for (auto &g : next) {
    if (g.label != w->label || g.permission != permission || g.tree != tree || g.value != *normalized) continue;
    g.added_at = added;
    uint64_t id = g.id;
    if (grants::save_file(im.grant_dir, im.grant_app, next) != 0) {
      say("warn", "cannot write the grants file; using a session grant");
      return 0;
    }
    im.persisted = std::move(next);
    im.rebuild_session_caps();
    return id;
  }
  if (next.size() >= grants::kMaxEntries) {
    say("warn", "a persisted grant was not stored: more than 1024 entries");
    return 0;
  }
  grants::Entry e;
  e.id = allocate_grant_id(im);
  e.label = w->label;
  e.permission = std::move(permission);
  e.scope = "fs";
  e.value = std::move(*normalized);
  e.tree = tree;
  e.added_at = added;
  next.push_back(e);
  if (grants::save_file(im.grant_dir, im.grant_app, next) != 0) {
    say("warn", "cannot write the grants file; using a session grant");
    return 0;
  }
  im.persisted = std::move(next);
  im.rebuild_session_caps();
  return e.id;
}

GrantRevocation Runtime::revoke_grant(uint64_t window_id, uint64_t grant_id) {
  GrantRevocation result;
  RuntimeImpl &im = *impl_;
  WindowState *w = im.window(window_id);
  if (!w) return result;
  auto it = im.grants.find(window_id);
  if (it != im.grants.end()) {
    auto &list = it->second;
    auto g = std::find_if(list.begin(), list.end(), [&](const SessionGrant &x) { return x.id == grant_id; });
    if (g != list.end()) {
      list.erase(g);
      im.rebuild_session_caps();
      result.found = true;
      return result;
    }
  }
  if (!w->from_manifest) return result;
  auto g = std::find_if(im.persisted.begin(), im.persisted.end(), [&](const grants::Entry &x) {
    return x.id == grant_id && x.label == w->label;
  });
  if (g == im.persisted.end()) return result;
  auto next = im.persisted;
  next.erase(next.begin() + (g - im.persisted.begin()));
  if (int e = grants::save_file(im.grant_dir, im.grant_app, next)) {
    if (im.grant_log) im.grant_log("warn", "cannot write the grants file; the grant stays");
    result.found = true;
    result.persisted = true;
    result.saved = false;
    result.error = e;
    return result;
  }
  im.persisted = std::move(next);
  im.rebuild_session_caps();
  result.found = true;
  result.persisted = true;
  return result;
}

std::vector<grants::Entry> Runtime::persisted_grants(uint64_t window_id) const {
  WindowState *w = impl_->window(window_id);
  if (!w || !w->from_manifest) return {};
  std::vector<grants::Entry> out;
  for (const auto &g : impl_->persisted)
    if (g.label == w->label) out.push_back(g);
  return out;
}

tureen_window *Runtime::native_window(uint64_t window_id) const {
  WindowState *w = impl_->window(window_id);
  return w ? w->pal : nullptr;
}

uint64_t Runtime::window_id_of(tureen_window *pal) const {
  WindowState *w = impl_->window(pal);
  return w ? w->id : 0;
}

bool Runtime::submit(std::function<void()> fn) { return impl_->submit(std::move(fn)); }

bool Runtime::post_main(std::function<void()> fn) {
  auto *p = new std::function<void()>(std::move(fn));
  tureen_status s = tureen_pal_post_main(
      [](void *arg) {
        std::unique_ptr<std::function<void()>> f(static_cast<std::function<void()> *>(arg));
        (*f)();
      },
      p);
  if (s != TUREEN_OK) {
    delete p;
    return false;
  }
  return true;
}
const std::string &Runtime::bridge_js() const { return impl_->bridge; }

Stats Runtime::stats() const {
  Stats s = impl_->stats;
  s.windows_alive = impl_->windows.size();
  s.tasks_alive = impl_->tasks->load();
  for (auto &w : impl_->windows) {
    s.calls_alive += w.second->calls.size();
    s.streams_alive += w.second->streams.size();
  }
  return s;
}

static void cb_message(void *ctx, tureen_window *w, const char *origin, const uint8_t *m, size_t n,
                       tureen_reply *r) {
  static_cast<Runtime *>(ctx)->handle_message(w, origin, m, n, r);
}
static void cb_scheme(void *ctx, tureen_window *w, tureen_scheme_request *req) {
  static_cast<Runtime *>(ctx)->handle_scheme(w, req);
}
static int cb_navigate(void *ctx, tureen_window *w, const char *url) {
  return static_cast<Runtime *>(ctx)->handle_navigate(w, url) ? 1 : 0;
}
static void cb_close(void *ctx, tureen_window *w) { static_cast<Runtime *>(ctx)->handle_close(w); }
static void cb_document(void *ctx, tureen_window *w) { static_cast<Runtime *>(ctx)->handle_document(w); }
static int cb_close_request(void *ctx, tureen_window *w) {
  return static_cast<Runtime *>(ctx)->handle_close_request(w);
}
static int cb_quit_request(void *ctx) { return static_cast<Runtime *>(ctx)->handle_quit_request(); }
static void cb_window_geometry(void *ctx, tureen_window *w) {
  static_cast<Runtime *>(ctx)->handle_window_geometry(w);
}

tureen_status Runtime::init() {
  g_main_thread = std::this_thread::get_id();
  tureen_pal_callbacks cb{};
  cb.ctx = this;
  cb.on_message = cb_message;
  cb.on_scheme = cb_scheme;
  cb.on_navigate = cb_navigate;
  cb.on_close = cb_close;
  cb.on_document = cb_document;
  cb.on_close_request = cb_close_request;
  cb.on_quit_request = cb_quit_request;
  cb.on_window_geometry = cb_window_geometry;
  tureen_status s = tureen_pal_init(&cb);
  if (s != TUREEN_OK) return s;
  return tureen_pal_scheme_register("tureen");
}

std::optional<uint64_t> Runtime::open_window(const WindowOptions &o, tureen_status *status) {
  RuntimeImpl &im = *impl_;
  if (status) *status = TUREEN_ERROR;
  std::string label = o.label;
  if (label.empty()) label = window_by_label("main") ? "window-" + std::to_string(impl_->next_window) : "main";
  if (!ops::check_format("window-label", label) || window_by_label(label)) return std::nullopt;
  auto say = [&im](const char *level, const std::string &message) {
    if (im.window_state_log) im.window_state_log(level, message);
  };
  int width = o.width, height = o.height;
  int x = 0, y = 0;
  bool has_position = false, maximized = false;
  winstate::Entry saved;
  if (o.state && im.window_state_usable) {
    auto it = im.window_states.find(label);
    if (it != im.window_states.end() && it->second.geometry) {
      saved = it->second;
      int ax = 0, ay = 0, aw = 0, ah = 0;
      if (tureen_pal_screen_work_area(saved.x, saved.y, saved.width, saved.height, &ax, &ay, &aw, &ah) !=
          TUREEN_OK) {
        say("warn", "window state for \"" + label + "\" ignored: the platform reports no screen area");
      } else if (aw <= 0 || ah <= 0) {
        say("warn", "window state for \"" + label + "\" ignored: the visible screen area is empty");
      } else {
        // Clamp: a window larger than the screen shrinks, an off-screen
        // position moves fully onto the nearest visible screen.
        saved.width = std::min(std::max(saved.width, o.min_width), aw);
        saved.height = std::min(std::max(saved.height, o.min_height), ah);
        saved.x = std::clamp(saved.x, ax, ax + aw - saved.width);
        saved.y = std::clamp(saved.y, ay, ay + ah - saved.height);
        width = saved.width;
        height = saved.height;
        x = saved.x;
        y = saved.y;
        has_position = true;
        maximized = saved.maximized;
      }
    }
  }
  tureen_window_desc d{};
  d.title = o.title.c_str();
  d.width = width;
  d.height = height;
  d.url = o.url.c_str();
  std::string init = "globalThis.__tureen_label=" + json::write(json::Value::string(label)) +
                     ";\n((adaptInvoke)=>{\n" + impl_->bridge + "\n})(" + impl_->invoke_adapter + ");\n" +
                     impl_->init_extra;
  d.init_js = init.data();
  d.init_js_len = init.size();
  d.devtools = o.devtools ? 1 : 0;
  d.initial_load = o.initial_load;
  d.hidden = o.visible ? 0 : 1;
  d.min_width = o.min_width;
  d.min_height = o.min_height;
  d.center = (!has_position && o.center) ? 1 : 0;
  d.background_color = o.background_color.empty() ? nullptr : o.background_color.c_str();
  d.title_bar_style = static_cast<int>(o.title_bar_style);
  d.hidden_title = o.hidden_title ? 1 : 0;
  d.theme = static_cast<int>(o.theme);
  d.prevent_overflow = o.prevent_overflow ? 1 : 0;
  d.has_traffic_light_position = o.has_traffic_light_position ? 1 : 0;
  d.traffic_light_x = o.traffic_light_x;
  d.traffic_light_y = o.traffic_light_y;
  d.has_position = has_position ? 1 : 0;
  d.x = x;
  d.y = y;
  d.maximized = maximized ? 1 : 0;
  tureen_window *w = nullptr;
  tureen_status created = tureen_pal_window_create(&d, &w);
  if (status) *status = created;
  if (created != TUREEN_OK || !w) return std::nullopt;
  // The PAL loads the URL from the main loop, so no callback for `w` can
  // arrive before it is registered here.
  uint64_t id = impl_->next_window++;
  auto ws = std::make_unique<WindowState>();
  ws->id = id;
  ws->pal = w;
  ws->label = std::move(label);
  ws->title = o.title;
  ws->from_manifest = o.from_manifest;
  ws->visible = o.visible;
  ws->persist_state = o.state;
  if (has_position) {
    ws->normal = saved;
    ws->normal.maximized = false;
    ws->normal_valid = true;
  } else if (o.state) {
    // Remember the geometry before a maximize; a save while maximized needs
    // the normal size, not the zoomed frame.
    int x0 = 0, y0 = 0, w0 = 0, h0 = 0;
    if (tureen_pal_window_get_position(w, &x0, &y0) == TUREEN_OK &&
        tureen_pal_window_get_size(w, &w0, &h0) == TUREEN_OK) {
      ws->normal.geometry = true;
      ws->normal.x = x0;
      ws->normal.y = y0;
      ws->normal.width = w0;
      ws->normal.height = h0;
      ws->normal_valid = true;
    }
  }
  impl_->windows.emplace(id, std::move(ws));
  impl_->by_pal[w] = id;
  // Persisted grants are applied to manifest windows only, before the page
  // loads (the PAL loads the URL from the main loop).
  if (o.from_manifest) impl_->rebuild_session_caps();
  return id;
}

void Runtime::close_window(uint64_t id) {
  if (WindowState *w = impl_->window(id)) tureen_pal_window_close(w->pal);
}

bool Runtime::request_close(uint64_t id, bool force) {
  WindowState *w = impl_->window(id);
  if (!w) return false;
  // A guarded window stays open until the page answers, even if this is a
  // second request: one pending request is not repeated and does not time out.
  if (!force && !impl_->close_gate(*w)) return false;
  w->close_pending = false;
  tureen_pal_window_close(w->pal);  // force path: on_close follows
  return true;
}

void Runtime::set_close_guard(uint64_t id, bool enabled) {
  WindowState *w = impl_->window(id);
  if (!w) return;
  w->close_guard = enabled;
  if (enabled) return;
  bool was_pending = w->close_pending;
  w->close_pending = false;
  // Disabling the guard is not an answer to a pending quit: the quit is
  // cancelled and a later attempt asks again.
  if (was_pending) impl_->pending_quit_code.reset();
}

void Runtime::cancel_close(uint64_t id) {
  WindowState *w = impl_->window(id);
  if (!w || !w->close_pending) return;
  w->close_pending = false;
  // A window that answers "stay open" cancels a quit that was waiting on it.
  impl_->pending_quit_code.reset();
}

int Runtime::handle_close_request(tureen_window *pw) {
  WindowState *w = impl_->window(pw);
  if (!w) return 1;  // already gone
  return impl_->close_gate(*w) ? 1 : 0;
}

bool Runtime::quit_gate() {
  bool allow = true;
  for (auto &kv : impl_->windows) {
    if (!kv.second->close_guard) continue;
    allow = false;
    impl_->close_gate(*kv.second);  // coalesces a pending request
  }
  return allow;
}

int Runtime::handle_quit_request() {
  // A guarded window stays open and the quit is cancelled, but the request
  // stays pending: a later forced close resumes it with the same exit code.
  save_all_window_states();
  if (!quit_gate()) {
    if (!impl_->pending_quit_code) impl_->pending_quit_code = 0;
    return 0;
  }
  int code = impl_->pending_quit_code.value_or(0);
  impl_->pending_quit_code.reset();
  tureen_pal_quit(code);
  return 1;
}

std::optional<uint64_t> Runtime::window_by_label(std::string_view label) const {
  for (const auto &kv : impl_->windows)
    if (kv.second->label == label) return kv.first;
  return std::nullopt;
}

std::optional<WindowInfo> Runtime::window_info(uint64_t id) const {
  WindowState *w = impl_->window(id);
  if (!w) return std::nullopt;
  WindowInfo i;
  i.id = id;
  i.label = w->label;
  i.title = w->title;
  i.visible = w->visible;
  tureen_pal_window_get_size(w->pal, &i.width, &i.height);
  int fullscreen = 0;
  if (tureen_pal_window_get_fullscreen(w->pal, &fullscreen) == TUREEN_OK) i.fullscreen = fullscreen != 0;
  int maximized = 0;
  if (tureen_pal_window_get_maximized(w->pal, &maximized) == TUREEN_OK) i.maximized = maximized != 0;
  return i;
}

std::vector<WindowInfo> Runtime::windows() const {
  std::vector<WindowInfo> out;
  for (const auto &kv : impl_->windows)
    if (auto i = window_info(kv.first)) out.push_back(*i);
  return out;
}

bool Runtime::set_window_title(uint64_t id, const std::string &title) {
  WindowState *w = impl_->window(id);
  if (!w || tureen_pal_window_set_title(w->pal, title.c_str()) != TUREEN_OK) return false;
  w->title = title;
  return true;
}

bool Runtime::set_window_size(uint64_t id, int width, int height) {
  WindowState *w = impl_->window(id);
  if (!w || tureen_pal_window_set_size(w->pal, width, height) != TUREEN_OK) return false;
  for (auto &fn : impl_->geometry_changed) fn(id);
  return true;
}

bool Runtime::set_window_maximized(uint64_t id, bool maximized) {
  WindowState *w = impl_->window(id);
  return w && tureen_pal_window_set_maximized(w->pal, maximized ? 1 : 0) == TUREEN_OK;
}

bool Runtime::toggle_window_maximized(uint64_t id) {
  WindowState *w = impl_->window(id);
  if (!w) return false;
  int maximized = 0;
  if (tureen_pal_window_get_maximized(w->pal, &maximized) != TUREEN_OK) return false;
  return tureen_pal_window_set_maximized(w->pal, maximized ? 0 : 1) == TUREEN_OK;
}

tureen_status Runtime::start_window_drag(uint64_t id) {
  WindowState *w = impl_->window(id);
  if (!w) return TUREEN_INVALID_ARGUMENT;
  return tureen_pal_window_start_drag(w->pal);
}

bool Runtime::focus_window(uint64_t id) {
  WindowState *w = impl_->window(id);
  if (!w || tureen_pal_window_focus(w->pal) != TUREEN_OK) return false;
  w->visible = true;  // focusing shows the window
  return true;
}

bool Runtime::set_window_visible(uint64_t id, bool visible) {
  WindowState *w = impl_->window(id);
  if (!w || tureen_pal_window_set_visible(w->pal, visible ? 1 : 0) != TUREEN_OK) return false;
  w->visible = visible;
  return true;
}

bool Runtime::eval_in_window(uint64_t id, const std::string &js) {
  WindowState *w = impl_->window(id);
  return w && tureen_pal_webview_eval(w->pal, js.data(), js.size()) == TUREEN_OK;
}

namespace {
struct SnapshotCall {
  std::function<void(bool, std::string)> done;
};
void snapshot_done(void *ctx, tureen_status st, const uint8_t *png, size_t len) {
  std::unique_ptr<SnapshotCall> c(static_cast<SnapshotCall *>(ctx));
  if (st == TUREEN_OK && png)
    c->done(true, std::string(reinterpret_cast<const char *>(png), len));
  else
    c->done(false, {});
}
}  // namespace

bool Runtime::snapshot_window(uint64_t id, std::function<void(bool ok, std::string png)> done) {
  WindowState *w = impl_->window(id);
  if (!w) return false;
  auto *c = new SnapshotCall{std::move(done)};
  if (tureen_pal_window_snapshot(w->pal, snapshot_done, c) != TUREEN_OK) {
    delete c;
    return false;
  }
  return true;
}

bool Runtime::set_dev_origin(std::string origin) {
  // Only http on a loopback host with an explicit port, no path.
  static const char *const kHosts[] = {"http://127.0.0.1:", "http://localhost:", "http://[::1]:"};
  for (const char *h : kHosts) {
    std::string_view p(h);
    if (origin.compare(0, p.size(), p) != 0) continue;
    std::string_view port = std::string_view(origin).substr(p.size());
    if (port.empty() || port.size() > 5) return false;
    for (char c : port)
      if (c < '0' || c > '9') return false;
    impl_->dev_origin = std::move(origin);
    return true;
  }
  return false;
}

std::string Runtime::page_origin() const {
  return impl_->dev_origin.empty() ? std::string("tureen://app") : impl_->dev_origin;
}

const char *Runtime::default_csp() {
  return "default-src 'self'; script-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self' data: blob:; "
         "media-src 'self' blob:; connect-src 'self'; object-src 'none'; base-uri 'none'; frame-ancestors 'none'";
}

void Runtime::add_init_script(std::string js) { impl_->init_extra += "\n" + js; }
void Runtime::set_test_invoke_adapter(std::string expression) {
  if (impl_->dev_mode) impl_->invoke_adapter = std::move(expression);
}

int Runtime::run() { return tureen_pal_run(); }
void Runtime::quit(int code) {
  // Persist window geometry before the app goes away. A quit that a guarded
  // window vetoes has still saved the current geometry, which is harmless.
  save_all_window_states();
  // Ask every guarded window first. A veto cancels the quit without closing
  // any window; a later forced close resumes it.
  if (!quit_gate()) {
    impl_->pending_quit_code = code;
    return;
  }
  impl_->pending_quit_code.reset();
  tureen_pal_quit(code);
}

void Runtime::handle_window_geometry(tureen_window *pw) {
  RuntimeImpl &im = *impl_;
  WindowState *w = im.window(pw);
  if (!w) return;
  for (auto &fn : im.geometry_changed) fn(w->id);
  if (!w->persist_state || !im.window_state_usable) return;
  // Debounce: a drag or resize produces a burst of callbacks.
  im.cancel_timer(w->state_timer);
  w->state_timer = im.start_timer(500, TimerKind::WindowState, w->id, 0);
}

void Runtime::emit(uint64_t window_id, std::string_view name, const json::Value &payload, bool lossless) {
  if (window_id == 0) {
    for (auto &w : impl_->windows) impl_->emit_one(*w.second, name, payload, lossless);
    return;
  }
  if (WindowState *w = impl_->window(window_id)) impl_->emit_one(*w, name, payload, lossless);
}

std::optional<uint64_t> Runtime::open_stream(uint64_t window_id, StreamProducer producer, std::string mime) {
  WindowState *w = impl_->window(window_id);
  if (!w || !producer) return std::nullopt;
  if (w->streams.size() >= limits_.open_streams) {
    impl_->stats.limit_rejects++;
    return std::nullopt;
  }
  auto s = std::make_shared<StreamState>();
  s->id = impl_->next_stream++;
  s->window_id = window_id;
  s->producer = std::move(producer);
  s->mime = std::move(mime);
  s->idle_timer = impl_->start_timer(limits_.stream_idle_ms, TimerKind::StreamIdle, window_id, s->id);
  w->streams.emplace(s->id, s);
  impl_->stats.streams_opened++;
  impl_->pump(*w, s);  // fill the first window of credit ahead of time
  return s->id;
}

void Runtime::handle_message(tureen_window *pw, const char *origin, const uint8_t *msg, size_t len,
                             tureen_reply *reply) {
  RuntimeImpl &im = *impl_;
  WindowState *w = im.window(pw);
  if (!w) {
    reply_now(reply, result_envelope(nullptr, Result::error(code::kInternal, "unknown window")));
    return;
  }
  if (!origin || (std::strcmp(origin, "tureen://app") != 0 && (im.dev_origin.empty() || im.dev_origin != origin))) {
    im.stats.invalid++;
    reply_now(reply, result_envelope(nullptr, Result::error(code::kPermissionDenied, "origin not allowed")));
    return;
  }
  if (len > limits_.message_bytes) {
    im.stats.limit_rejects++;
    reply_now(reply, result_envelope(nullptr, Result::error(code::kLimit, "message too large")));
    return;
  }
  json::Limits jl;
  jl.max_bytes = limits_.message_bytes;
  jl.max_depth = limits_.json_depth;
  auto parsed = json::parse(std::string_view(reinterpret_cast<const char *>(msg), len), jl);
  if (!parsed.ok()) {
    im.stats.invalid++;
    const char *c = parsed.error == json::ParseError::TooDeep ? code::kLimit : code::kInvalidArgument;
    reply_now(reply, result_envelope(nullptr, Result::error(c, "malformed message")));
    return;
  }
  Envelope e;
  if (!decode_envelope(parsed.value, e)) {
    im.stats.invalid++;
    reply_now(reply, result_envelope(e.id, Result::error(code::kInvalidArgument, e.error)));
    return;
  }
  if (e.kind == "cancel") {
    auto it = w->calls.find(*e.id->as_int());
    if (it != w->calls.end()) {
      auto c = it->second;
      c->request_cancel();
      im.stats.cancelled++;
      im.finish(c, Result::error(code::kCancelled, "cancelled"));
    }
    reply_now(reply, "null");
    return;
  }
  if (e.kind == "event") {
    im.trace_event(*w, e.name, "from-page");
    auto it = im.listeners.find(e.name);
    if (it != im.listeners.end()) {
      json::Value none;
      for (auto &fn : it->second) fn(w->id, e.payload ? *e.payload : none);
    }
    reply_now(reply, "null");
    return;
  }
  auto c = std::make_shared<CallState>();
  c->reply = reply;
  im.dispatch_call(*w, e, std::move(c), origin);
}

void Runtime::handle_scheme(tureen_window *pw, tureen_scheme_request *req) {
  RuntimeImpl &im = *impl_;
  WindowState *w = im.window(pw);
  const char *url = tureen_pal_scheme_url(req);
  std::string path, query;
  if (!w || !url || !split_app_url(url, path, query)) {
    tureen_pal_scheme_fail(req, 404, "not found");
    return;
  }
  constexpr std::string_view kIpc = "/__tureen/";
  if (path.compare(0, kIpc.size(), kIpc) == 0) {
    std::string_view rest = std::string_view(path).substr(kIpc.size());
    if (rest == "call") {
      im.scheme_call(*w, req, query);
      return;
    }
    constexpr std::string_view kStream = "stream/";
    if (rest.substr(0, kStream.size()) == kStream) {
      im.scheme_stream(*w, req, rest.substr(kStream.size()), query);
      return;
    }
    if (rest == "file") {
      im.scheme_file(*w, req, query);
      return;
    }
    tureen_pal_scheme_fail(req, 404, "not found");
    return;
  }
  im.scheme_asset(req, path);
}

bool Runtime::handle_navigate(tureen_window *, const char *url) {
  if (!url) return false;
  std::string_view u(url);
  const std::string &dev = impl_->dev_origin;
  if (!dev.empty() && u.size() > dev.size() && u.compare(0, dev.size(), dev) == 0 && u[dev.size()] == '/') return true;
  // Phase 2: only the app's own pages. External links open through the
  // shell module (Phase 6), never inside the app window.
  return u.substr(0, 13) == "tureen://app/" || u == "about:blank" || u == "about:srcdoc";
}

void Runtime::handle_close(tureen_window *pw) {  RuntimeImpl &im = *impl_;
  WindowState *w = im.window(pw);
  if (!w) return;
  // The PAL drops pending replies and scheme requests itself: mark calls
  // finished without answering them.
  for (auto &kv : w->calls) {
    auto &c = kv.second;
    c->request_cancel();
    c->done = true;
    if (c->trace) im.complete_trace(c, Result::error(code::kCancelled, "window closed"));
    c->reply = nullptr;
    c->scheme = nullptr;
    im.cancel_timer(c->timer);
    im.stats.cancelled++;
  }
  w->calls.clear();
  for (auto &kv : w->streams) {
    auto &s = kv.second;
    s->closed = true;
    s->cancel->store(true, std::memory_order_release);
    s->waiting.clear();
    im.cancel_timer(s->idle_timer);
    im.stats.streams_closed++;
  }
  w->streams.clear();
  for (auto &kv : w->rates) im.cancel_timer(kv.second.flush_timer);
  // Save the final geometry before the PAL window goes away (P5a).
  if (w->persist_state) save_window_state(w->id);
  uint64_t id = w->id;
  std::string label = w->label;
  im.by_pal.erase(pw);
  im.windows.erase(id);
  // Session grants end with the window; persisted grants stay in the store
  // but their allow rules leave the policy with the window.
  im.grants.erase(id);
  im.rebuild_session_caps();
  for (auto &fn : im.window_closed) fn(id);
  if (im.windows.empty()) {
    if (im.last_window_closed) im.last_window_closed();
  } else if (im.pending_quit_code) {
    // A quit was waiting on this window. Ask the remaining windows again;
    // a guarded window that is still pending vetoes without a second event.
    int code = *im.pending_quit_code;
    im.pending_quit_code.reset();
    quit(code);
  }
}

void Runtime::handle_document(tureen_window *pw) {
  RuntimeImpl &im = *impl_;
  WindowState *w = im.window(pw);
  if (!w) return;
  for (auto &fn : im.document_changed) fn(w->id);
  // Navigation or reload: every call and stream of the old document ends.
  std::vector<std::shared_ptr<CallState>> calls;
  for (auto &kv : w->calls) calls.push_back(kv.second);
  for (auto &c : calls) {
    c->request_cancel();
    im.stats.cancelled++;
    im.finish(c, Result::error(code::kCancelled, "page navigated"));
  }
  std::vector<std::shared_ptr<StreamState>> streams;
  for (auto &kv : w->streams) streams.push_back(kv.second);
  for (auto &s : streams) im.close_stream(*w, s, 410);
  for (auto &kv : w->rates) {
    im.cancel_timer(kv.second.flush_timer);
    kv.second.pending.reset();
  }
  // The close handler belonged to the old document. Keep the guard, but a
  // pending request cannot be answered now; drop it and cancel a quit that
  // was waiting on it.
  if (w->close_pending) {
    w->close_pending = false;
    im.pending_quit_code.reset();
  }
}

}  // namespace tureen
