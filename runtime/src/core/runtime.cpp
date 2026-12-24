// Runtime core: IPC bridge, custom scheme routing, streams, events, timers.
// Implements specs/core/IPC.md. All state is owned by the main thread; the
// task pool only runs blocking handlers and stream producers.
#include "runtime.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <random>
#include <set>
#include <thread>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "../safety/callback_context.h"
#include "asset_file.h"
#include "plugin_model.h"
#include "sidecar_supervisor.h"
#include "window_state.h"

namespace tureen {

const char *runtime_version() { return "0.6.0"; }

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

void asset_stream_release(void *raw) {
  std::unique_ptr<AssetStream> owner(static_cast<AssetStream *>(raw));
}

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

struct SchemeResponder {
  std::function<void(int, const char *, const char *, const uint8_t *, size_t)> finish;
  std::function<void(int, const char *)> fail;
  std::function<void()> on_drop;
  bool done = false;
  ~SchemeResponder() {
    if (done || !on_drop) return;
    done = true;
    auto fn = std::move(on_drop);
    fn();
  }
  void ok(int status, const char *mime, const char *headers, const uint8_t *data, size_t len) {
    if (done) return;
    done = true;
    if (finish) finish(status, mime, headers, data, len);
  }
  void error(int status, const char *message) {
    if (done) return;
    done = true;
    if (fail) fail(status, message);
  }
};

struct SchemeRequestData {
  std::string method;
  tureen_scheme_request *pal = nullptr;
  const uint8_t *dev_body = nullptr;
  size_t dev_body_len = 0;
  std::shared_ptr<SchemeResponder> responder;
  tureen_status read_body(const uint8_t *&data, size_t &len) const {
    if (pal) return tureen_pal_scheme_body(pal, &data, &len);
    data = dev_body;
    len = dev_body_len;
    return TUREEN_OK;
  }
};

struct CallState {
  std::unique_ptr<json::Value> trace;
  int64_t started_ns = 0;
  int64_t id = 0;
  uint64_t window_id = 0;
  tureen_reply *reply = nullptr;            // message channel
  std::shared_ptr<SchemeResponder> scheme;  // byte channel
  uint64_t timer = 0;
  std::shared_ptr<std::atomic<bool>> cancel = std::make_shared<std::atomic<bool>>(false);
  bool done = false;  // main thread only
  std::function<void()> on_cancel;
  std::string cancel_code = "E_CANCELLED";
  void request_cancel(const char *why = "E_CANCELLED") {
    cancel_code = why ? why : "E_CANCELLED";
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
  std::map<uint64_t, std::shared_ptr<SchemeResponder>> waiting;  // requested, not produced yet
  uint64_t idle_timer = 0;
  std::shared_ptr<std::atomic<bool>> cancel = std::make_shared<std::atomic<bool>>(false);
  // External (sidecar) streams: chunks are pushed by plugin callbacks and
  // credit is returned to the supervisor as the page consumes them.
  bool external = false;
  std::function<void(uint64_t chunks)> on_credit;
  std::function<void(const std::string &code)> on_page_cancel;
  std::function<void()> on_closed;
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
  std::string route_token;  // dev-mode loopback HTTP window binding (unguessable)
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

struct PluginRuntime {
  std::string name, version, start = "lazy";
  int abi = 1;
  std::string binary_path;
  uint64_t binary_size = 0;
  std::string binary_blake3;
  plugin::OpsFile ops_file;
  std::unique_ptr<plugin::CompiledOps> compiled;
  std::unique_ptr<sidecar::Supervisor> supervisor;
};

struct PluginInputState {
  std::string port;
  uint32_t sidecar_stream = 0;
  uint64_t next_seq = 0;
  bool pull_in_flight = false;
  bool page_eof = false;
  bool closed = false;
  uint64_t idle_timer = 0;
  int64_t bytes = 0;
  int64_t chunks = 0;
  int64_t credits = 0;
};

struct PluginCallContext {
  uint64_t host_call_id = 0;
  PluginRuntime *plugin = nullptr;
  const plugin::CompiledOps::Entry *entry = nullptr;
  uint64_t window_id = 0;
  int64_t page_call_id = 0;
  std::shared_ptr<CallState> call;
  bool result_received = false;
  bool result_ok = false;
  bool closing = false;
  std::map<std::string, uint64_t> port_page_streams;  // public port -> page stream id
  std::map<uint64_t, uint32_t> page_stream_to_sidecar;  // page stream id -> sidecar stream id
  std::set<uint64_t> open_page_streams;
  std::map<std::string, PluginInputState> inputs;  // named JS-to-native input ports
  uint64_t generation = 0;
  int64_t stream_bytes = 0;
  int64_t stream_chunks = 0;
  int64_t credits_granted = 0;
  int64_t input_bytes = 0;
  int64_t input_chunks = 0;
  int64_t input_credits = 0;
};

enum class TimerKind : uint8_t { CallTimeout, StreamIdle, InputIdle, EventFlush, WindowState };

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
  std::vector<std::string> stream_ports;
  std::string name;
  const json::Value *payload = nullptr;
  std::string error;
  std::string upload_port;
  std::string code;
  std::string message;
};

static bool bridge_error_code(std::string_view c) {
  for (const char *k : {"E_PERMISSION_DENIED", "E_INVALID_ARGUMENT", "E_NOT_FOUND", "E_ALREADY_EXISTS",
                        "E_UNSUPPORTED", "E_CANCELLED", "E_TIMEOUT", "E_LIMIT", "E_IO", "E_NETWORK", "E_BUSY",
                        "E_SIGNATURE", "E_INTERNAL", "E_PLUGIN_CRASHED", "E_PROTOCOL"})
    if (c == k) return true;
  return false;
}

static std::atomic<std::thread::id> g_main_thread{std::thread::id()};
static bool on_main_thread() { return std::this_thread::get_id() == g_main_thread.load(); }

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
    if (!take_id() || !only({"k", "id", "op", "args", "timeoutMs", "streams"})) return false;
    if (const json::Value *sv = root.get("streams")) {
      if (!sv->is_array() || sv->items().size() > 8) {
        e.error = "streams must be an array of at most 8 ports";
        return false;
      }
      for (const auto &it : sv->items()) {
        if (!it.is_string() || it.text().empty() || it.text().size() > 128 ||
            it.text().find('\0') != std::string::npos) {
          e.error = "invalid stream port";
          return false;
        }
        if (std::find(e.stream_ports.begin(), e.stream_ports.end(), it.text()) != e.stream_ports.end()) {
          e.error = "duplicate stream port";
          return false;
        }
        e.stream_ports.push_back(it.text());
      }
    }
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
  if (e.kind == "upload-error") {
    if (!take_id() || !only({"k", "id", "port", "code", "message"})) return false;
    const json::Value *port = root.get("port"), *code = root.get("code");
    if (!port || !port->is_string() || port->text().empty() || port->text().size() > 128) {
      e.error = "invalid upload port";
      return false;
    }
    if (!code || !code->is_string() || !bridge_error_code(code->text())) {
      e.error = "invalid upload error code";
      return false;
    }
    e.upload_port = port->text();
    e.code = code->text();
    if (const json::Value *m = root.get("message"); m && m->is_string()) {
      e.message = m->text();
      if (e.message.size() > 4096) e.message.resize(4096);
    }
    return true;
  }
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
  // A client may lock lifetime(); that must not prolong responder access.
  std::shared_ptr<int> responder_anchor = std::make_shared<int>(0);
  std::shared_ptr<int> lifetime = std::make_shared<int>(0);
  Runtime *rt = nullptr;
  Limits lim;
  std::unordered_map<std::string, OpEntry> ops;
  std::map<std::string, std::unique_ptr<PluginRuntime>> plugins;
  std::map<std::string, PluginRuntime *> plugin_ops;
  std::map<uint64_t, std::shared_ptr<PluginCallContext>> plugin_calls;
  std::function<void(const std::string &, const std::string &)> plugin_logger;
  std::map<std::string, std::vector<std::function<void(uint64_t, const json::Value &)>>> listeners;
  AssetLookup assets;
  Authorizer authorize;
  policy::Policy policy;
  std::string app_id = "dev.tureen.app", app_version = "0.0.0";
  std::string app_data, resources;
  bool dev_mode = false;
  std::function<void(json::Value)> dev_trace;
  std::function<void()> last_window_closed;
  std::vector<std::function<void(uint64_t)>> window_closed;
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
        c->request_cancel(code::kTimeout);
        stats.timed_out++;
        finish(c, Result::error(code::kTimeout, "timed out"));
        return;
      }
      case TimerKind::StreamIdle: {
        auto it = w->streams.find(t.key);
        if (it == w->streams.end()) return;
        it->second->idle_timer = 0;
        if (it->second->on_page_cancel) {
          auto fn = std::move(it->second->on_page_cancel);
          it->second->on_page_cancel = nullptr;
          fn(code::kTimeout);
        }
        close_stream(*w, it->second, 408);
        return;
      }
      case TimerKind::InputIdle: {
        std::shared_ptr<PluginCallContext> found;
        PluginInputState *input = nullptr;
        for (auto &kv : plugin_calls) {
          auto &ctx = kv.second;
          if (ctx->window_id != w->id || ctx->page_call_id != static_cast<int64_t>(t.key)) continue;
          auto it = ctx->inputs.find(t.name);
          if (it == ctx->inputs.end()) return;
          found = ctx;
          input = &it->second;
          break;
        }
        if (!found || !input) return;
        input->idle_timer = 0;
        if (input->closed) return;
        input->closed = true;
        input->pull_in_flight = false;
        post_upload_abort(found->window_id, found->page_call_id, input->port, code::kTimeout);
        if (found->plugin && found->plugin->supervisor)
          found->plugin->supervisor->close_input_stream(found->host_call_id, input->sidecar_stream, code::kTimeout);
        maybe_finalize_plugin(found);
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
      auto responder = c->scheme;
      c->scheme.reset();
      if (r.kind == Result::Kind::Bytes) {
        responder->ok(200, "application/octet-stream", "x-tureen-ok: 1\n",
                      reinterpret_cast<const uint8_t *>(r.bytes.data()), r.bytes.size());
      } else {
        std::string s = result_envelope(&id, r);
        responder->ok(200, "application/json", nullptr, reinterpret_cast<const uint8_t *>(s.data()), s.size());
      }
    }
  }


  // Enforcement point (specs/security/SECURITY_MODEL.md#enforcement-point):
  // permission, then argument validation, then scopes, then the app hook.
  // The origin is fixed by handle_message and the scheme handler, which only
  // accept the app origin (and, in dev runtimes, the loopback dev server
  // origin that stands in for it); it never comes from the message.
  std::optional<Result> check_call(const WindowState &w, const std::string &name, json::Value &args,
                                   json::Value *trace) {
    const ops::OpSpec *spec = ops::find(name);
    const plugin::CompiledOps::Entry *pe = nullptr;
    if (!spec) {
      auto found = find_plugin_op(name);
      pe = found.second;
      spec = pe ? &pe->spec : nullptr;
    }
    if (spec) {
      if (trace && pe) trace->set("plugin", json::Value::string(std::string(pe->model.op.substr(0, pe->model.op.find('.')))));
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
        if (pe) {
          std::string err;
          if (!pe->validate_params(args, err)) {
            record();
            stats.invalid++;
            return Result::error(code::kInvalidArgument, err);
          }
        } else if (auto err = ops::validate(*spec->params, args)) {
          record();
          stats.invalid++;
          return Result::error(code::kInvalidArgument, *err);
        }
        if (spec->scope.name) {
          if (pe && spec->scope.kind && std::strcmp(spec->scope.kind, "path") == 0) {
            // Resolve symlinks and . / .. before the policy check, then send
            // the canonical path to the sidecar. Runtime-private paths are
            // reserved even when an allow rule or user grant matches.
            const json::Value *v = args.get(spec->scope.param);
            if (!v) {
              record();
              stats.invalid++;
              return Result::error(code::kInvalidArgument,
                                   std::string("params.") + spec->scope.param + ": missing path");
            }
            if (!v->is_string()) {
              record();
              stats.invalid++;
              return Result::error(code::kInvalidArgument,
                                   std::string("params.") + spec->scope.param + ": expected string");
            }
            auto canonical = asset::canonical_path(v->text());
            if (!canonical) {
              record();
              stats.denied++;
              return Result::error(code::kInvalidArgument,
                                   std::string("params.") + spec->scope.param + ": expected an absolute path");
            }
            // canonical_path returns the platform spelling (backslashes and a
            // drive letter on Windows); private_paths are normalized with '/'.
            auto canonical_for_scope = policy::normalize_scope_path(*canonical);
            if (!canonical_for_scope) {
              record();
              stats.denied++;
              return Result::error(code::kInvalidArgument,
                                   std::string("params.") + spec->scope.param + ": expected an absolute path");
            }
            bool ci = policy.case_insensitive_paths;
            auto fold = [ci](char c) {
              return ci ? static_cast<char>(std::tolower(static_cast<unsigned char>(c))) : c;
            };
            auto under = [&](const std::string &path, const std::string &parent) {
              if (parent == "/") return true;
              if (path.size() < parent.size()) return false;
              for (size_t i = 0; i < parent.size(); i++)
                if (fold(path[i]) != fold(parent[i])) return false;
              return path.size() == parent.size() || path[parent.size()] == '/';
            };
            for (const auto &base : private_paths) {
              if (!under(*canonical_for_scope, base)) continue;
              stats.denied++;
              return Result::error(code::kPermissionDenied,
                                   "permission \"" + std::string(spec->permission) + "\" denied (reserved-path)");
            }
            json::Value updated = json::Value::object();
            std::string param = spec->scope.param;
            for (const auto &f : args.fields())
              updated.set(f.first, f.first == param ? json::Value::string(*canonical) : f.second);
            args = std::move(updated);
          }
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

  static bool stream_ports_match(const plugin::CompiledOps::Entry &entry, const Envelope &e) {
    if (entry.model.input_streams.size() != e.stream_ports.size()) return false;
    for (const auto &port : entry.model.input_streams)
      if (std::find(e.stream_ports.begin(), e.stream_ports.end(), port) == e.stream_ports.end()) return false;
    return true;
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
    } else if (!ops.count(e.op) && !find_plugin_op(e.op).first) {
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
    if (auto found = find_plugin_op(e.op); found.first && found.second) {
      if (!stream_ports_match(*found.second, e)) {
        finish(c, Result::error(code::kInvalidArgument, "params: missing or unknown input stream"));
        return;
      }
      dispatch_plugin_call(w, e, *found.first, *found.second, c);
      return;
    }
    if (!e.stream_ports.empty()) {
      finish(c, Result::error(code::kInvalidArgument, "streams are only supported for plugin operations"));
      return;
    }
    const OpEntry &op = ops[e.op];
    w.calls.emplace(c->id, c);
    uint32_t timeout = op.opts.timeout_ms ? op.opts.timeout_ms : lim.default_timeout_ms;
    if (e.timeout_ms) timeout = static_cast<uint32_t>(std::min<int64_t>(*e.timeout_ms, lim.max_timeout_ms));
    c->timer = start_timer(timeout, TimerKind::CallTimeout, w.id, static_cast<uint64_t>(c->id));

    Responder responder;
    responder.call_ = c;
    responder.owner_ = std::shared_ptr<RuntimeImpl>(responder_anchor, this);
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

  void dispatch_plugin_call(WindowState &w, const Envelope &e, PluginRuntime &pr,
                            const plugin::CompiledOps::Entry &entry, std::shared_ptr<CallState> c) {
    w.calls.emplace(c->id, c);
    uint64_t host_call_id = 0;
    sidecar::StreamSetup setup;
    sidecar::CallError err;
    if (!pr.supervisor || !pr.supervisor->start_call(entry, c->args, c->body, host_call_id, setup, err)) {
      finish(c, Result::error(err.code.empty() ? code::kInternal : err.code, err.message, err.details));
      return;
    }
    auto ctx = std::make_shared<PluginCallContext>();
    ctx->host_call_id = host_call_id;
    ctx->plugin = &pr;
    ctx->entry = &entry;
    ctx->window_id = w.id;
    ctx->page_call_id = c->id;
    ctx->call = c;
    ctx->generation = pr.supervisor->generation();
    if (c->trace) {
      c->trace->set("pluginOrigin", json::Value::string("plugin:" + pr.name));
      c->trace->put("sidecarGeneration", json::Value::number(static_cast<int64_t>(ctx->generation)));
    }
    for (const auto &kv : setup.output_streams) {
      uint64_t pid = open_plugin_page_stream(w, *ctx, kv.first, kv.second);
      if (!pid) {
        pr.supervisor->cancel_call(host_call_id);
        pr.supervisor->close_call(host_call_id);
        finish(c, Result::error(code::kLimit, "too many open streams"));
        return;
      }
      ctx->port_page_streams[kv.first] = pid;
      ctx->page_stream_to_sidecar[pid] = kv.second;
      ctx->open_page_streams.insert(pid);
    }
    for (const auto &kv : setup.input_streams) {
      if (kv.first == "$body") continue;
      PluginInputState in;
      in.port = kv.first;
      in.sidecar_stream = kv.second;
      in.idle_timer = start_timer(lim.stream_idle_ms, TimerKind::InputIdle, w.id, static_cast<uint64_t>(c->id), kv.first);
      ctx->inputs.emplace(kv.first, std::move(in));
    }
    c->on_cancel = [this, host_call_id] {
      auto it = plugin_calls.find(host_call_id);
      if (it == plugin_calls.end()) return;
      auto ctx = it->second;
      std::string ccode = ctx->call ? ctx->call->cancel_code : std::string(code::kCancelled);
      abort_plugin_call(ctx, ccode);
    };
    plugin_calls[host_call_id] = ctx;
    for (auto &kv : ctx->inputs) request_plugin_input_pull(w, *ctx, kv.second);
    uint32_t timeout = e.timeout_ms ? static_cast<uint32_t>(std::min<int64_t>(*e.timeout_ms, lim.max_timeout_ms))
                                    : entry.model.has_timeout ? entry.model.timeout_ms : lim.default_timeout_ms;
    if (timeout) c->timer = start_timer(timeout, TimerKind::CallTimeout, w.id, static_cast<uint64_t>(c->id));
    plugin_trace("call", pr.name, entry.name, w.id, "generation " + std::to_string(pr.supervisor->generation()));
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

  // ---- plugin host ----------------------------------------------------------
  static int status_for_code(const std::string &code) {
    if (code == code::kCancelled) return 410;
    if (code == code::kTimeout) return 408;
    if (code == code::kLimit) return 429;
    if (code == "E_PLUGIN_CRASHED") return 502;
    if (code == "E_PROTOCOL") return 506;
    return 500;
  }

  void plugin_log(const std::string &level, const std::string &message) {
    if (plugin_logger) plugin_logger(level, message);
    else std::fprintf(stderr, "tureen: %s: %s\n", level.c_str(), message.c_str());
    if (dev_mode && dev_trace) {
      auto v = json::Value::object();
      v.set("kind", json::Value::string("plugin"));
      v.set("event", json::Value::string("log"));
      v.set("level", json::Value::string(level));
      v.set("message", json::Value::string(message));
      dev_trace(std::move(v));
    }
  }

  void plugin_trace(const std::string &event, std::string_view plugin, std::string_view op, uint64_t window_id,
                    const std::string &detail = {}) {
    if (!dev_mode || !dev_trace) return;
    auto v = json::Value::object();
    v.set("kind", json::Value::string("plugin"));
    v.set("event", json::Value::string(event));
    if (!plugin.empty()) v.set("plugin", json::Value::string(std::string(plugin)));
    if (!op.empty()) v.set("operation", json::Value::string(std::string(op)));
    if (!detail.empty()) v.set("detail", json::Value::string(detail));
    if (WindowState *w = window(window_id)) v.set("window", json::Value::string(w->label));
    dev_trace(std::move(v));
  }

  std::pair<PluginRuntime *, const plugin::CompiledOps::Entry *> find_plugin_op(std::string_view op) const {
    auto it = plugin_ops.find(std::string(op));
    if (it == plugin_ops.end()) return {nullptr, nullptr};
    PluginRuntime *pr = it->second;
    const plugin::CompiledOps::Entry *e = pr->compiled ? pr->compiled->find(op) : nullptr;
    return {pr, e};
  }

  bool plugin_inputs_open(const PluginCallContext &ctx) const {
    for (const auto &kv : ctx.inputs)
      if (!kv.second.closed) return true;
    return false;
  }

  void update_input_trace(PluginCallContext &ctx) {
    if (!ctx.call || !ctx.call->trace) return;
    ctx.call->trace->put("inputBytes", json::Value::number(ctx.input_bytes));
    ctx.call->trace->put("inputChunks", json::Value::number(ctx.input_chunks));
    ctx.call->trace->put("inputCredits", json::Value::number(ctx.input_credits));
  }

  void post_upload_msg(const WindowState &w, const json::Value &v) {
    if (!w.pal) return;
    std::string s = json::write(v);
    tureen_pal_webview_post(w.pal, reinterpret_cast<const uint8_t *>(s.data()), s.size());
  }

  void post_upload_abort(uint64_t window_id, int64_t call_id, const std::string &port, const std::string &code) {
    WindowState *w = window(window_id);
    if (!w) return;
    auto v = json::Value::object();
    v.set("k", json::Value::string("upload-abort"));
    v.set("call", json::Value::number(call_id));
    if (!port.empty()) v.set("port", json::Value::string(port));
    v.set("code", json::Value::string(code));
    post_upload_msg(*w, v);
  }

  void reset_input_timer(PluginCallContext &ctx, PluginInputState &in) {
    cancel_timer(in.idle_timer);
    in.idle_timer = start_timer(lim.stream_idle_ms, TimerKind::InputIdle, ctx.window_id,
                                static_cast<uint64_t>(ctx.page_call_id), in.port);
  }

  void request_plugin_input_pull(WindowState &w, PluginCallContext &ctx, PluginInputState &in) {
    if (ctx.closing || in.closed || in.page_eof || in.pull_in_flight) return;
    if (!ctx.entry || !ctx.plugin || !ctx.plugin->supervisor) return;
    in.pull_in_flight = true;
    in.credits++;
    ctx.input_credits++;
    update_input_trace(ctx);
    reset_input_timer(ctx, in);
    auto v = json::Value::object();
    v.set("k", json::Value::string("upload-pull"));
    v.set("call", json::Value::number(ctx.page_call_id));
    v.set("port", json::Value::string(in.port));
    v.set("chunkBytes", json::Value::number(static_cast<int64_t>(ctx.entry->model.stream_chunk_bytes)));
    post_upload_msg(w, v);
  }

  void abort_plugin_inputs(PluginCallContext &ctx, const std::string &code, bool notify_sidecar) {
    for (auto &kv : ctx.inputs) {
      PluginInputState &in = kv.second;
      if (in.closed) continue;
      in.closed = true;
      in.pull_in_flight = false;
      cancel_timer(in.idle_timer);
      if (notify_sidecar && ctx.plugin && ctx.plugin->supervisor)
        ctx.plugin->supervisor->close_input_stream(ctx.host_call_id, in.sidecar_stream, code);
      post_upload_abort(ctx.window_id, ctx.page_call_id, in.port, code);
    }
  }

  void maybe_finalize_plugin(const std::shared_ptr<PluginCallContext> &ctx) {
    if (!ctx) return;
    if (!ctx->open_page_streams.empty()) return;
    if (plugin_inputs_open(*ctx)) return;
    if (!ctx->closing && !ctx->result_received) return;
    bool has_streams = ctx->entry &&
                       (!ctx->entry->model.output_streams.empty() || !ctx->entry->model.input_streams.empty());
    if (!ctx->closing && dev_mode && dev_trace && ctx->plugin &&
        (has_streams || ctx->stream_bytes || ctx->stream_chunks || ctx->credits_granted || ctx->input_bytes ||
         ctx->input_chunks || ctx->input_credits)) {
      auto v = json::Value::object();
      v.set("kind", json::Value::string("ipc"));
      v.set("event", json::Value::string("stream-summary"));
      if (WindowState *w = window(ctx->window_id)) v.set("window", json::Value::string(w->label));
      if (ctx->entry) v.set("operation", json::Value::string(ctx->entry->name));
      v.set("plugin", json::Value::string(ctx->plugin->name));
      v.set("pluginOrigin", json::Value::string("plugin:" + ctx->plugin->name));
      v.set("sidecarGeneration", json::Value::number(static_cast<int64_t>(ctx->generation)));
      v.set("streamBytes", json::Value::number(ctx->stream_bytes));
      v.set("streamChunks", json::Value::number(ctx->stream_chunks));
      v.set("streamCredits", json::Value::number(ctx->credits_granted));
      v.set("inputBytes", json::Value::number(ctx->input_bytes));
      v.set("inputChunks", json::Value::number(ctx->input_chunks));
      v.set("inputCredits", json::Value::number(ctx->input_credits));
      dev_trace(std::move(v));
    }
    for (auto &kv : ctx->inputs) cancel_timer(kv.second.idle_timer);
    ctx->closing = true;
    if (ctx->plugin && ctx->plugin->supervisor) ctx->plugin->supervisor->close_call(ctx->host_call_id);
    plugin_calls.erase(ctx->host_call_id);
  }

  void plugin_stream_closed(uint64_t host_call_id, uint64_t page_stream_id) {
    auto it = plugin_calls.find(host_call_id);
    if (it == plugin_calls.end()) return;
    auto ctx = it->second;
    ctx->open_page_streams.erase(page_stream_id);
    ctx->page_stream_to_sidecar.erase(page_stream_id);
    maybe_finalize_plugin(ctx);
  }

  void close_context_page_streams(PluginCallContext &ctx, const std::string &code) {
    std::vector<uint64_t> ids(ctx.open_page_streams.begin(), ctx.open_page_streams.end());
    WindowState *w = window(ctx.window_id);
    int status = status_for_code(code);
    for (uint64_t pid : ids) {
      bool closed = false;
      if (w) {
        auto it = w->streams.find(pid);
        if (it != w->streams.end()) {
          it->second->on_page_cancel = nullptr;
          it->second->on_credit = nullptr;
          close_stream(*w, it->second, status);
          closed = true;
        }
      }
      if (!closed) {
        ctx.open_page_streams.erase(pid);
        ctx.page_stream_to_sidecar.erase(pid);
      }
    }
  }

  uint64_t open_plugin_page_stream(WindowState &w, PluginCallContext &ctx, const std::string &port,
                                   uint32_t sidecar_stream_id) {
    if (w.streams.size() >= lim.open_streams) {
      stats.limit_rejects++;
      return 0;
    }
    auto s = std::make_shared<StreamState>();
    s->id = next_stream++;
    s->window_id = w.id;
    s->external = true;
    s->idle_timer = start_timer(lim.stream_idle_ms, TimerKind::StreamIdle, w.id, s->id);
    uint64_t host_call = ctx.host_call_id;
    uint64_t page_id = s->id;
    s->on_credit = [this, host_call, sidecar_stream_id](uint64_t chunks) {
      auto it = plugin_calls.find(host_call);
      if (it == plugin_calls.end()) return;
      auto &ctx = *it->second;
      ctx.credits_granted += static_cast<int64_t>(chunks);
      if (ctx.call && ctx.call->trace) {
        ctx.call->trace->put("streamCredits", json::Value::number(ctx.credits_granted));
        ctx.call->trace->put("streamBytes", json::Value::number(ctx.stream_bytes));
        ctx.call->trace->put("streamChunks", json::Value::number(ctx.stream_chunks));
      }
      if (ctx.plugin && ctx.plugin->supervisor)
        ctx.plugin->supervisor->grant_output_credit(host_call, sidecar_stream_id, static_cast<uint32_t>(chunks));
    };
    s->on_page_cancel = [this, host_call, sidecar_stream_id](const std::string &code) {
      auto it = plugin_calls.find(host_call);
      if (it == plugin_calls.end()) return;
      if (it->second->plugin && it->second->plugin->supervisor)
        it->second->plugin->supervisor->close_output_stream(host_call, sidecar_stream_id, code);
    };
    s->on_closed = [this, host_call, page_id] { plugin_stream_closed(host_call, page_id); };
    w.streams.emplace(page_id, s);
    stats.streams_opened++;
    (void)port;
    return page_id;
  }

  void deliver_plugin_chunk(uint64_t window_id, uint64_t page_id, std::string data, bool last) {
    WindowState *w = window(window_id);
    if (!w) return;
    auto it = w->streams.find(page_id);
    if (it == w->streams.end()) return;
    auto s = it->second;
    if (s->closed) return;
    cancel_timer(s->idle_timer);
    s->idle_timer = start_timer(lim.stream_idle_ms, TimerKind::StreamIdle, w->id, s->id);
    Chunk chunk{std::move(data), last};
    uint64_t seq = s->next_seq++;
    if (last) s->finished = true;
    auto wit = s->waiting.find(seq);
    if (wit != s->waiting.end()) {
      auto req = wit->second;
      s->waiting.erase(wit);
      s->ready.emplace(seq, std::move(chunk));
      serve_chunk(*w, s, seq, req);
      if (s->closed) return;
    } else {
      s->ready.emplace(seq, std::move(chunk));
    }
    if (s->finished) {
      for (auto wit2 = s->waiting.begin(); wit2 != s->waiting.end();) {
        wit2->second->error(404, "past the end of the stream");
        wit2 = s->waiting.erase(wit2);
      }
    }
  }

  void cancel_window_plugin_calls(uint64_t window_id, const std::string &code) {
    std::vector<std::shared_ptr<PluginCallContext>> list;
    for (auto &kv : plugin_calls)
      if (kv.second->window_id == window_id && !kv.second->closing) list.push_back(kv.second);
    for (auto &ctx : list) abort_plugin_call(ctx, code);
  }

  void abort_plugin_call(const std::shared_ptr<PluginCallContext> &ctx, const std::string &code) {
    if (!ctx) return;
    ctx->closing = true;
    if (ctx->plugin && ctx->plugin->supervisor) ctx->plugin->supervisor->cancel_call(ctx->host_call_id);
    abort_plugin_inputs(*ctx, code, false);
    close_context_page_streams(*ctx, code);
    maybe_finalize_plugin(ctx);
  }

  size_t cancel_all_plugin_calls(const std::string &reason) {
    std::vector<std::shared_ptr<PluginCallContext>> contexts;
    for (auto &kv : plugin_calls) contexts.push_back(kv.second);
    for (auto &ctx : contexts) {
      if (ctx->call && !ctx->call->done)
        finish(ctx->call, Result::error(code::kCancelled, reason));
      abort_plugin_inputs(*ctx, code::kCancelled, false);
      close_context_page_streams(*ctx, code::kCancelled);
      ctx->closing = true;
    }
    plugin_calls.clear();
    return contexts.size();
  }

  void on_plugin_result(uint64_t host_call_id, const sidecar::CallResult &res) {
    auto it = plugin_calls.find(host_call_id);
    if (it == plugin_calls.end()) return;
    auto ctx = it->second;
    if (ctx->result_received) return;
    ctx->result_received = true;
    ctx->result_ok = res.ok;
    if (res.ok && ctx->entry && ctx->entry->model.returns_bytes) {
      ctx->stream_bytes += static_cast<int64_t>(res.bytes.size());
      ctx->stream_chunks += 1;
    }
    auto c = ctx->call;
    if (c && c->trace) {
      c->trace->put("sidecarGeneration", json::Value::number(static_cast<int64_t>(ctx->generation)));
      c->trace->put("streamBytes", json::Value::number(ctx->stream_bytes));
      c->trace->put("streamChunks", json::Value::number(ctx->stream_chunks));
      c->trace->put("streamCredits", json::Value::number(ctx->credits_granted));
      update_input_trace(*ctx);
    }
    if (ctx->plugin) {
      const char *op = ctx->entry ? ctx->entry->name.c_str() : "";
      plugin_trace("result", ctx->plugin->name, op, ctx->window_id,
                   res.ok ? "ok" : res.code);
    }
    if (!c) {
      ctx->closing = true;
      abort_plugin_inputs(*ctx, res.ok ? code::kInternal : res.code, false);
      close_context_page_streams(*ctx, res.ok ? code::kInternal : res.code);
      maybe_finalize_plugin(ctx);
      return;
    }
    if (res.ok) {
      if (ctx->entry->model.returns_bytes) {
        finish(c, Result::binary(res.bytes));
      } else {
        json::Value value = res.value;
        if (value.is_object()) {
          for (const auto &kv : ctx->port_page_streams)
            value.set(kv.first, json::Value::number(static_cast<int64_t>(kv.second)));
        }
        finish(c, Result::ok(std::move(value)));
      }
      maybe_finalize_plugin(ctx);
    } else {
      if (!c->done) finish(c, Result::error(res.code, res.message, res.details));
      ctx->closing = true;
      abort_plugin_inputs(*ctx, res.code, false);
      close_context_page_streams(*ctx, res.code);
      maybe_finalize_plugin(ctx);
    }
  }

  void on_plugin_event(uint64_t host_call_id, const std::string &name, const json::Value &payload) {
    auto it = plugin_calls.find(host_call_id);
    if (it == plugin_calls.end()) return;
    auto ctx = it->second;
    if (ctx->closing) return;
    WindowState *w = window(ctx->window_id);
    if (!w) return;
    bool lossless = ctx->plugin && ctx->plugin->compiled && ctx->plugin->compiled->event_lossless(name);
    emit_one(*w, name, payload, lossless);
  }

  void on_plugin_chunk(uint64_t host_call_id, uint32_t stream_id, std::string data, bool last) {
    auto it = plugin_calls.find(host_call_id);
    if (it == plugin_calls.end()) return;
    auto ctx = it->second;
    ctx->stream_bytes += static_cast<int64_t>(data.size());
    ctx->stream_chunks++;
    if (ctx->call && ctx->call->trace) {
      ctx->call->trace->put("streamBytes", json::Value::number(ctx->stream_bytes));
      ctx->call->trace->put("streamChunks", json::Value::number(ctx->stream_chunks));
    }
    for (const auto &kv : ctx->page_stream_to_sidecar)
      if (kv.second == stream_id) {
        deliver_plugin_chunk(ctx->window_id, kv.first, std::move(data), last);
        return;
      }
  }

  void on_plugin_input_ready(uint64_t host_call_id, uint32_t stream_id) {
    auto it = plugin_calls.find(host_call_id);
    if (it == plugin_calls.end()) return;
    auto ctx = it->second;
    if (ctx->closing) return;
    if (ctx->result_received && !ctx->result_ok) return;
    WindowState *w = window(ctx->window_id);
    if (!w) return;
    for (auto &kv : ctx->inputs) {
      if (kv.second.sidecar_stream != stream_id) continue;
      request_plugin_input_pull(*w, *ctx, kv.second);
      return;
    }
  }

  void on_plugin_input_closed(uint64_t host_call_id, uint32_t stream_id, const std::string &code) {
    auto it = plugin_calls.find(host_call_id);
    if (it == plugin_calls.end()) return;
    auto ctx = it->second;
    for (auto &kv : ctx->inputs) {
      PluginInputState &in = kv.second;
      if (in.sidecar_stream != stream_id) continue;
      if (in.closed) return;
      in.closed = true;
      in.pull_in_flight = false;
      cancel_timer(in.idle_timer);
      if (!code.empty() && !ctx->closing) post_upload_abort(ctx->window_id, ctx->page_call_id, in.port, code);
      maybe_finalize_plugin(ctx);
      return;
    }
  }

  void close_plugin_input_for_page_error(uint64_t window_id, int64_t call_id, const std::string &port,
                                         const std::string &code, const std::string &message) {
    for (auto &kv : plugin_calls) {
      auto ctx = kv.second;
      if (ctx->window_id != window_id || ctx->page_call_id != call_id || ctx->closing) continue;
      auto it = ctx->inputs.find(port);
      if (it == ctx->inputs.end()) return;
      PluginInputState &in = it->second;
      if (in.closed) return;
      in.closed = true;
      in.pull_in_flight = false;
      cancel_timer(in.idle_timer);
      if (ctx->plugin && ctx->plugin->supervisor)
        ctx->plugin->supervisor->close_input_stream(ctx->host_call_id, in.sidecar_stream, code);
      if (dev_mode && dev_trace) plugin_trace("input-error", ctx->plugin ? ctx->plugin->name : "", ctx->entry ? ctx->entry->name : "",
                                              window_id, code + (message.empty() ? "" : ": " + message));
      maybe_finalize_plugin(ctx);
      return;
    }
  }

  void on_plugin_stream_error(uint64_t host_call_id, uint32_t stream_id, const std::string &code) {
    auto it = plugin_calls.find(host_call_id);
    if (it == plugin_calls.end()) return;
    auto ctx = it->second;
    for (const auto &kv : ctx->page_stream_to_sidecar) {
      if (kv.second != stream_id) continue;
      WindowState *w = window(ctx->window_id);
      if (w) {
        auto sit = w->streams.find(kv.first);
        if (sit != w->streams.end()) {
          sit->second->on_page_cancel = nullptr;
          sit->second->on_credit = nullptr;
          close_stream(*w, sit->second, status_for_code(code));
        }
      }
      break;
    }
  }

  // ---- streams ----
  void close_stream(WindowState &w, std::shared_ptr<StreamState> s, int fail_status) {
    if (s->closed) return;
    s->closed = true;
    s->cancel->store(true, std::memory_order_release);
    s->on_credit = nullptr;
    s->on_page_cancel = nullptr;
    cancel_timer(s->idle_timer);
    for (auto &kv : s->waiting) kv.second->error(fail_status ? fail_status : 410, "stream closed");
    s->waiting.clear();
    s->ready.clear();
    w.streams.erase(s->id);
    stats.streams_closed++;
    if (s->on_closed) {
      auto fn = std::move(s->on_closed);
      s->on_closed = nullptr;
      fn();
    }
  }

  void serve_chunk(WindowState &w, const std::shared_ptr<StreamState> &s, uint64_t seq,
                   const std::shared_ptr<SchemeResponder> &req) {
    auto it = s->ready.find(seq);
    if (it == s->ready.end()) {
      if (s->finished && seq >= s->next_seq) {
        req->error(404, "past the end of the stream");
        return;
      }
      if (seq < s->next_seq || s->waiting.count(seq)) {
        req->error(409, "chunk already requested");
        return;
      }
      s->waiting[seq] = req;
      pump(w, s);
      return;
    }
    Chunk c = std::move(it->second);
    s->ready.erase(it);
    req->ok(200, s->mime.empty() ? "application/octet-stream" : s->mime.c_str(),
            c.last ? "x-tureen-last: 1\n" : "x-tureen-last: 0\n",
            reinterpret_cast<const uint8_t *>(c.data.data()), c.data.size());
    if (c.last) close_stream(w, s, 0);
  }

  void pump(WindowState &w, const std::shared_ptr<StreamState> &s) {
    if (s->external || s->producing || s->finished || s->closed) return;
    if (s->next_seq >= s->acked + lim.stream_window) return;  // no credit
    s->producing = true;
    size_t max = lim.stream_chunk;
    uint64_t wid = w.id;
    std::weak_ptr<RuntimeImpl> owner = std::shared_ptr<RuntimeImpl>(responder_anchor, this);
    bool ok = submit([owner, s, max, wid] {
      Chunk chunk;
      CancelToken token(s->cancel);
      if (token.cancelled()) return;
      bool produced_ok = s->producer(chunk.data, max, chunk.last, token) && chunk.data.size() <= max;
      Runtime::post_main([owner, s, wid, produced_ok, chunk = std::move(chunk)]() mutable {
        if (s->cancel->load()) return;
        auto live = owner.lock();
        if (!live) return;
        auto *target = live.get();
        live.reset();  // reentrant teardown must invalidate other completions
        target->produced(wid, s, produced_ok, std::move(chunk));
      });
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
      auto req = wit->second;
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
        it->second->error(404, "past the end of the stream");
        it = s->waiting.erase(it);
      }
      return;
    }
    pump(*w, s);
  }

  // ---- scheme ----
  SchemeRequestData make_pal_request(tureen_scheme_request *req) {
    SchemeRequestData d;
    const char *m = tureen_pal_scheme_method(req);
    d.method = m ? m : "";
    d.pal = req;
    auto responder = std::make_shared<SchemeResponder>();
    tureen_scheme_request *p = req;
    responder->finish = [p](int status, const char *mime, const char *headers, const uint8_t *data, size_t len) {
      tureen_pal_scheme_finish(p, status, mime, headers, data, len);
    };
    responder->fail = [p](int status, const char *message) { tureen_pal_scheme_fail(p, status, message); };
    d.responder = std::move(responder);
    return d;
  }

  void scheme_stream(WindowState &w, const SchemeRequestData &req, std::string_view rest, const std::string &query) {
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
      req.responder->error(400, "bad stream request");
      return;
    }
    if (rest.substr(slash + 1) == "close") {
      // The page cancelled its ReadableStream.
      auto it = w.streams.find(sid);
      if (it != w.streams.end()) {
        if (it->second->on_page_cancel) {
          auto fn = std::move(it->second->on_page_cancel);
          it->second->on_page_cancel = nullptr;
          fn(code::kCancelled);
        }
        close_stream(w, it->second, 410);
      }
      req.responder->ok(204, "text/plain", nullptr, nullptr, 0);
      return;
    }
    auto ack_s = query_param(query, "ack");
    if (!ack_s || !parse_u64(*ack_s, ack) || !parse_u64(rest.substr(slash + 1), seq)) {
      req.responder->error(400, "bad stream request");
      return;
    }
    auto it = w.streams.find(sid);
    if (it == w.streams.end()) {
      req.responder->error(404, "no such stream");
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
      req.responder->error(429, "E_LIMIT credit");
      return;
    }
    if (ack > s->acked) {
      uint64_t delta = ack - s->acked;
      s->acked = ack;
      s->ready.erase(s->ready.begin(), s->ready.lower_bound(s->acked));
      if (s->on_credit) s->on_credit(delta);
    }
    cancel_timer(s->idle_timer);
    s->idle_timer = start_timer(lim.stream_idle_ms, TimerKind::StreamIdle, w.id, s->id);
    serve_chunk(w, s, seq, req.responder);
    if (!s->closed) pump(w, s);  // the new ack may have opened credit
  }

  void scheme_upload(WindowState &w, const SchemeRequestData &req, const std::string &query) {
    if (req.method != "POST") {
      req.responder->error(405, "POST only");
      return;
    }
    auto parse_u64 = [](const std::string &text, uint64_t &n) {
      if (text.empty() || text.size() > 19) return false;
      n = 0;
      for (char c : text) {
        if (c < '0' || c > '9') return false;
        n = n * 10 + static_cast<uint64_t>(c - '0');
      }
      return n <= static_cast<uint64_t>(INT64_MAX);
    };
    auto call_s = query_param(query, "call"), port = query_param(query, "port"), seq_s = query_param(query, "seq"),
         last_s = query_param(query, "last");
    uint64_t call_id = 0, seq = 0;
    if (!call_s || !port || !seq_s || !last_s || port->empty() || port->size() > 128 ||
        !parse_u64(*call_s, call_id) || !parse_u64(*seq_s, seq) || (*last_s != "0" && *last_s != "1")) {
      req.responder->error(400, "bad upload request");
      return;
    }
    const bool last = *last_s == "1";
    std::shared_ptr<PluginCallContext> found;
    PluginInputState *input = nullptr;
    for (auto &kv : plugin_calls) {
      auto &ctx = kv.second;
      if (ctx->window_id != w.id || ctx->page_call_id != static_cast<int64_t>(call_id)) continue;
      auto it = ctx->inputs.find(*port);
      if (it == ctx->inputs.end()) continue;
      found = ctx;
      input = &it->second;
      break;
    }
    if (!found || !input || found->closing || (found->result_received && !found->result_ok)) {
      req.responder->error(410, "input stream is closed");
      return;
    }
    if (input->closed || input->page_eof) {
      req.responder->error(410, "input stream is closed");
      return;
    }
    if (!input->pull_in_flight) {
      req.responder->error(409, "no upload pull outstanding");
      return;
    }
    if (seq != input->next_seq) {
      req.responder->error(409, "upload sequence mismatch");
      return;
    }
    const uint8_t *data = nullptr;
    size_t len = 0;
    tureen_status bs = req.read_body(data, len);
    if (bs == TUREEN_UNSUPPORTED) {
      req.responder->error(501, "request bodies are not available on this engine");
      return;
    }
    if (bs != TUREEN_OK) {
      req.responder->error(400, "cannot read upload chunk");
      return;
    }
    if (!found->entry || len > found->entry->model.stream_chunk_bytes) {
      stats.limit_rejects++;
      req.responder->error(413, "upload chunk too large");
      return;
    }
    std::string chunk(reinterpret_cast<const char *>(data), len);
    input->pull_in_flight = false;
    input->next_seq++;
    input->bytes += static_cast<int64_t>(len);
    input->chunks++;
    found->input_bytes += static_cast<int64_t>(len);
    found->input_chunks++;
    update_input_trace(*found);
    reset_input_timer(*found, *input);
    if (last) input->page_eof = true;
    sidecar::CallError err;
    if (!found->plugin || !found->plugin->supervisor ||
        !found->plugin->supervisor->write_input_chunk(found->host_call_id, input->sidecar_stream, std::move(chunk), last,
                                                       err)) {
      int status = err.code == code::kCancelled ? 410 : err.code == code::kLimit ? 413 : 409;
      req.responder->error(status, err.message.empty() ? "cannot write input chunk" : err.message.c_str());
      return;
    }
    req.responder->ok(204, "text/plain", nullptr, nullptr, 0);
  }

  void scheme_call(WindowState &w, const SchemeRequestData &req, const std::string &query) {
    if (req.method != "POST") {
      req.responder->error(405, "POST only");
      return;
    }
    auto env = query_param(query, "env");
    auto fail_json = [&](const json::Value *id, const char *c, const char *m) {
      std::string s = result_envelope(id, Result::error(c, m));
      req.responder->ok(200, "application/json", nullptr, reinterpret_cast<const uint8_t *>(s.data()),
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
    tureen_status bs = req.read_body(data, len);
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
    c->scheme = req.responder;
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
      auto stream = std::make_unique<AssetStream>();
      stream->file = std::move(file);
      stream->base = plan.start;
      stream->length = plan.length;
      tureen_pal_scheme_finish_stream(req, plan.status, mime.c_str(), (headers + slice).c_str(), plan.length,
                                      asset_stream_read, stream.release(), asset_stream_release);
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
  if (!call_ || owner_.expired()) return;
  auto finish = [owner = owner_, call = call_, r = std::move(r)]() mutable {
    // Teardown also runs on the main thread. Drop the anchor before
    // calling out so a reentrant shutdown invalidates all other replies.
    auto live = owner.lock();
    if (!live) return;
    auto *target = live.get();
    live.reset();
    target->finish(call, std::move(r));
  };
  if (on_main_thread()) return finish();
  Runtime::post_main(std::move(finish));
}
bool Responder::cancelled() const {
  return call_ && (owner_.expired() || call_->cancel->load(std::memory_order_acquire));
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
  impl_->responder_anchor.reset();
  impl_->lifetime.reset();
  for (auto &kv : impl_->plugins)
    if (kv.second->supervisor) kv.second->supervisor->shutdown();
  impl_->plugin_calls.clear();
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

namespace {
std::string runtime_host_target() {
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
#elif defined(__linux__)
#if defined(__aarch64__)
  return "linux-arm64";
#else
  return "linux-x64";
#endif
#else
  return "unknown";
#endif
}
bool valid_blake3_hex(std::string_view s) {
  if (s.size() != 64) return false;
  for (char c : s)
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  return true;
}
}  // namespace

void Runtime::set_app_info(const std::string &app_id, const std::string &app_version, const std::string &app_data_dir,
                           const std::string &resource_dir) {
  impl_->app_id = app_id;
  impl_->app_version = app_version;
  impl_->app_data = app_data_dir;
  impl_->resources = resource_dir;
}

std::string Runtime::configure_plugins(const std::string &registry_json, const std::string &base_dir) {
  RuntimeImpl &im = *impl_;
  // Reconfiguration (dev reload) cancels old-generation page calls and
  // streams with E_CANCELLED before stopping the old supervisors.
  size_t cancelled = im.cancel_all_plugin_calls("plugin reconfigured");
  if (cancelled && im.dev_mode && im.dev_trace)
    im.plugin_trace("reconfigure", "", "", 0, "cancelled " + std::to_string(cancelled));
  for (auto &kv : im.plugins)
    if (kv.second->supervisor) kv.second->supervisor->shutdown();
  im.plugin_calls.clear();
  im.plugin_ops.clear();
  im.plugins.clear();
  if (registry_json.empty()) return {};
  if (registry_json.size() > (4u << 20)) return "plugin registry is larger than 4 MiB";
  json::Limits lim;
  lim.max_bytes = 4u << 20;
  lim.max_depth = 64;
  auto pr = json::parse(registry_json, lim);
  if (!pr.ok() || !pr.value.is_object()) return "plugin registry is not valid JSON";
  for (const auto &f : pr.value.fields())
    if (f.first != "plugins") return "plugin registry has unknown key \"" + f.first + "\"";
  const json::Value *arr = pr.value.get("plugins");
  if (!arr || !arr->is_array()) return "plugin registry has no plugins array";
  if (arr->items().size() > 32) return "plugin registry has more than 32 plugins";
  size_t total_ops = 0;
  std::set<std::string> plugin_names;
  std::set<std::string> plugin_perms;
  struct Pending {
    std::unique_ptr<PluginRuntime> runtime;
  };
  std::vector<Pending> pending;
  std::map<std::string, PluginRuntime *> pending_ops;  // committed only after validation
  for (size_t i = 0; i < arr->items().size(); i++) {
    const json::Value &pv = arr->items()[i];
    std::string where = "plugins[" + std::to_string(i) + "]";
    if (!pv.is_object()) return where + ": expected an object";
    for (const auto &f : pv.fields()) {
      static const std::set<std::string> kKeys = {"name", "version", "minRuntime", "abi", "binary", "size", "blake3",
                                                  "start", "permissions", "ops"};
      if (!kKeys.count(f.first)) return where + "." + f.first + ": unknown key";
    }
    const json::Value *namev = pv.get("name"), *verv = pv.get("version"), *minv = pv.get("minRuntime"),
                      *abiv = pv.get("abi"), *binv = pv.get("binary"), *sizev = pv.get("size"),
                      *hashv = pv.get("blake3"), *startv = pv.get("start"), *permsv = pv.get("permissions"),
                      *opsv = pv.get("ops");
    if (!namev || !namev->is_string() || !valid_plugin_name(namev->text()))
      return where + ".name: invalid plugin name";
    if (!plugin_names.insert(namev->text()).second) return where + ".name: duplicate plugin";
    if (!verv || !verv->is_string() || !plugin::valid_version(verv->text()))
      return where + ".version: expected a semantic version";
    std::string min_runtime = "0.0.0";
    if (minv) {
      if (!minv->is_string() || !plugin::valid_version(minv->text()))
        return where + ".minRuntime: expected a semantic version";
      min_runtime = minv->text();
    }
    if (plugin::compare_versions(min_runtime, runtime_version()) > 0)
      return where + ".minRuntime: plugin requires runtime " + min_runtime + ", this runtime is " + runtime_version();
    if (!abiv || !abiv->is_number() || abiv->as_int().value_or(0) != 1)
      return where + ".abi: unsupported sidecar protocol ABI";
    if (!binv || !binv->is_string() || !plugin::valid_package_path(binv->text()))
      return where + ".binary: expected a package-relative path";
    if (!sizev || !sizev->is_number() || sizev->as_int().value_or(0) <= 0)
      return where + ".size: expected a positive integer";
    if (!hashv || !hashv->is_string() || !valid_blake3_hex(hashv->text()))
      return where + ".blake3: expected 64 lowercase hex characters";
    std::string start = "lazy";
    if (startv) {
      if (!startv->is_string() || (startv->text() != "lazy" && startv->text() != "eager"))
        return where + ".start: expected \"lazy\" or \"eager\"";
      start = startv->text();
    }
    auto rt = std::make_unique<PluginRuntime>();
    rt->name = namev->text();
    rt->version = verv->text();
    rt->abi = 1;
    rt->start = start;
    rt->binary_size = static_cast<uint64_t>(*sizev->as_int());
    rt->binary_blake3 = hashv->text();
    std::filesystem::path bp = std::filesystem::u8path(binv->text());
    if (bp.is_absolute()) return where + ".binary: must be relative to the plugin base directory";
    std::filesystem::path base = base_dir.empty() ? std::filesystem::current_path() : std::filesystem::u8path(base_dir);
    rt->binary_path = (base / bp).lexically_normal().u8string();
    plugin::Manifest manifest;
    manifest.name = rt->name;
    manifest.version = rt->version;
    manifest.kind = "sidecar";
    manifest.abi = 1;
    manifest.min_runtime = min_runtime;
    manifest.ops_path = "ops/" + rt->name + ".json";
    if (!permsv || !permsv->is_array() || permsv->items().empty())
      return where + ".permissions: expected a non-empty array";
    for (const auto &p : permsv->items()) {
      if (!p.is_string() || p.text().rfind(rt->name + ":", 0) != 0)
        return where + ".permissions: invalid permission";
      manifest.permissions.push_back(p.text());
      plugin_perms.insert(p.text());
    }
    if (!opsv || !opsv->is_object()) return where + ".ops: expected an object";
    std::string ops_text = json::write(*opsv);
    if (ops_text.size() > (1u << 20)) return where + ".ops: canonical operations JSON is larger than 1 MiB";
    if (opsv->get("ops") && opsv->get("ops")->is_array() && opsv->get("ops")->items().size() > 256)
      return where + ".ops: more than 256 operations";
    std::string oerr;
    auto ops = plugin::parse_ops(ops_text, rt->name, oerr);
    if (!ops) return where + ".ops: " + oerr;
    std::string verr;
    if (!plugin::validate_package(manifest, *ops, verr)) return where + ": " + verr;
    rt->ops_file = std::move(*ops);
    rt->compiled = std::make_unique<plugin::CompiledOps>();
    if (!rt->compiled->build(rt->name, rt->ops_file, verr)) return where + ": " + verr;
    total_ops += rt->compiled->entries().size();
    if (total_ops > 1024) return "plugin registry has more than 1024 operations";
    for (const auto &kv : rt->compiled->entries()) {
      if (ops::find(kv.first)) return where + ": operation \"" + kv.first + "\" collides with a core operation";
      if (pending_ops.count(kv.first)) return where + ": duplicate operation \"" + kv.first + "\"";
      pending_ops[kv.first] = rt.get();
    }
    pending.push_back({std::move(rt)});
  }
  // Validate capability permission names against core + loaded plugin set.
  auto known_perm = [&](const std::string &perm) {
    if (ops::find_permission(perm)) return true;
    if (plugin_perms.count(perm)) return true;
    if (perm.size() > 2 && perm.compare(perm.size() - 2, 2, ":*") == 0) {
      std::string mod = perm.substr(0, perm.size() - 2);
      if (plugin_names.count(mod)) return true;
      for (const auto &entry : ops::permissions())
        if (mod == entry.module) return true;
    }
    return false;
  };
  for (const auto &cap : im.policy.capabilities) {
    for (const auto &p : cap.permissions)
      if (!known_perm(p))
        return "capabilities." + cap.id + ": permission \"" + p + "\" is not declared by any plugin";
    for (const auto &p : cap.deny)
      if (!known_perm(p))
        return "capabilities." + cap.id + ": permission \"" + p + "\" is not declared by any plugin";
  }
  std::weak_ptr<int> weak = im.lifetime;
  RuntimeImpl *raw = &im;
  for (auto &pend : pending) {
    PluginRuntime &plug = *pend.runtime;
    sidecar::SupervisorConfig sc;
    sc.plugin = plug.name;
    sc.version = plug.version;
    sc.abi = plug.abi;
    sc.binary_path = plug.binary_path;
    sc.binary_size = plug.binary_size;
    sc.binary_blake3 = plug.binary_blake3;
    sc.runtime_version = runtime_version();
    sc.target = runtime_host_target();
    sc.app_id = im.app_id;
    sc.app_version = im.app_version;
    sc.app_data = im.app_data;
    sc.resources = im.resources;
    sc.eager = plug.start == "eager";
    sc.compiled = plug.compiled.get();
    sc.post_main = [weak, raw](std::function<void()> fn) {
      if (weak.expired()) return false;
      return Runtime::post_main([weak, raw, fn = std::move(fn)]() mutable {
        if (weak.expired()) return;
        (void)raw;
        fn();
      });
    };
    sc.log = [weak, raw](const std::string &level, const std::string &message) {
      if (weak.expired()) return;
      raw->plugin_log(level, message);
    };
    sidecar::Callbacks cb;
    cb.on_result = [weak, raw](uint64_t id, const sidecar::CallResult &res) {
      if (weak.expired()) return;
      raw->on_plugin_result(id, res);
    };
    cb.on_event = [weak, raw](uint64_t id, const std::string &name, const json::Value &payload) {
      if (weak.expired()) return;
      raw->on_plugin_event(id, name, payload);
    };
    cb.on_chunk = [weak, raw](uint64_t id, uint32_t stream, std::string data, bool last) {
      if (weak.expired()) return;
      raw->on_plugin_chunk(id, stream, std::move(data), last);
    };
    cb.on_stream_error = [weak, raw](uint64_t id, uint32_t stream, const std::string &code) {
      if (weak.expired()) return;
      raw->on_plugin_stream_error(id, stream, code);
    };
    cb.on_input_ready = [weak, raw](uint64_t id, uint32_t stream) {
      if (weak.expired()) return;
      raw->on_plugin_input_ready(id, stream);
    };
    cb.on_input_closed = [weak, raw](uint64_t id, uint32_t stream, const std::string &code) {
      if (weak.expired()) return;
      raw->on_plugin_input_closed(id, stream, code);
    };
    plug.supervisor = std::make_unique<sidecar::Supervisor>(std::move(sc), std::move(cb));
    im.plugins[plug.name] = std::move(pend.runtime);
  }
  im.plugin_ops = std::move(pending_ops);
  for (auto &kv : im.plugins) {
    if (kv.second->start == "eager") kv.second->supervisor->start_eager();
  }
  return {};
}

void Runtime::set_plugin_logger(std::function<void(const std::string &, const std::string &)> fn) {
  impl_->plugin_logger = std::move(fn);
}

void Runtime::shutdown_plugins() {
  for (auto &kv : impl_->plugins)
    if (kv.second->supervisor) kv.second->supervisor->shutdown();
  impl_->plugin_calls.clear();
}

std::string Runtime::plugin_state(const std::string &name) const {
  auto it = impl_->plugins.find(name);
  if (it == impl_->plugins.end() || !it->second->supervisor) return "unknown";
  return it->second->supervisor->state_name();
}

std::vector<std::string> Runtime::plugin_names() const {
  std::vector<std::string> names;
  for (const auto &kv : impl_->plugins) names.push_back(kv.first);
  return names;
}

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
  if (!fn) return false;
  auto task = std::make_unique<std::function<void()>>(std::move(fn));
  // The main thread may run the callback before the posting thread returns.
  auto *p = task.release();
  tureen_status s = tureen_pal_post_main(
      [](void *arg) {
        std::unique_ptr<std::function<void()>> f(static_cast<std::function<void()> *>(arg));
        (*f)();
      },
      p);
  if (s != TUREEN_OK) {
    task.reset(p);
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

namespace {
std::string make_window_route_token() {
  static constexpr std::string_view hex = "0123456789abcdef";
  std::random_device rd;
  std::string out;
  out.reserve(32);
  for (int i = 0; i < 16; i++) {
    unsigned char b = static_cast<unsigned char>(rd() & 0xff);
    out.push_back(hex[b >> 4]);
    out.push_back(hex[b & 15]);
  }
  return out;
}
}  // namespace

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
  std::string route_token = im.dev_mode ? make_window_route_token() : std::string();
  std::string init = "globalThis.__tureen_label=" + json::write(json::Value::string(label)) + ";\n";
  if (!route_token.empty())
    init += "globalThis.__TUREEN_WINDOW_TOKEN=" + json::write(json::Value::string(route_token)) + ";\n";
  init += "((adaptInvoke)=>{\n" + impl_->bridge + "\n})(" + impl_->invoke_adapter + ");\n" + impl_->init_extra;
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
  ws->route_token = std::move(route_token);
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

std::optional<uint64_t> Runtime::window_by_route_token(std::string_view token) const {
  if (token.empty()) return std::nullopt;
  for (const auto &kv : impl_->windows) {
    const std::string &t = kv.second->route_token;
    if (t.size() != token.size()) continue;
    unsigned char diff = 0;
    for (size_t i = 0; i < t.size(); i++) diff |= static_cast<unsigned char>(t[i] ^ token[i]);
    if (diff == 0) return kv.first;
  }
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
  return w && tureen_pal_window_set_size(w->pal, width, height) == TUREEN_OK;
}

tureen_status Runtime::set_window_theme(uint64_t id, WindowTheme theme) {
  WindowState *w = impl_->window(id);
  if (!w) return TUREEN_INVALID_ARGUMENT;
  return tureen_pal_window_set_theme(w->pal, static_cast<int>(theme));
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
  auto c = safety::callback::unpark<SnapshotCall>(ctx);
  if (!c) return;
  if (st == TUREEN_OK && png)
    c->done(true, std::string(reinterpret_cast<const char *>(png), len));
  else
    c->done(false, {});
}
}  // namespace

bool Runtime::snapshot_window(uint64_t id, std::function<void(bool ok, std::string png)> done) {
  WindowState *w = impl_->window(id);
  if (!w || !done) return false;
  auto c = safety::callback::park(SnapshotCall{std::move(done)});
  if (!c.valid()) return false;
  if (tureen_pal_window_snapshot(w->pal, snapshot_done, c.to_context()) != TUREEN_OK) {
    safety::callback::forget(c);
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
  if (!w || !w->persist_state || !im.window_state_usable) return;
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
  if (e.kind == "upload-error") {
    im.close_plugin_input_for_page_error(w->id, *e.id->as_int(), e.upload_port, e.code, e.message);
    reply_now(reply, "null");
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
      auto exchange = im.make_pal_request(req);
      im.scheme_call(*w, exchange, query);
      return;
    }
    if (rest == "upload") {
      auto exchange = im.make_pal_request(req);
      im.scheme_upload(*w, exchange, query);
      return;
    }
    constexpr std::string_view kStream = "stream/";
    if (rest.substr(0, kStream.size()) == kStream) {
      auto exchange = im.make_pal_request(req);
      im.scheme_stream(*w, exchange, rest.substr(kStream.size()), query);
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

void Runtime::handle_dev_http(uint64_t window_id, const std::string &method, const std::string &url,
                              const std::string &headers, const std::string &body,
                              std::function<void(int, const std::string &, const std::string &)> done) {
  (void)headers;
  RuntimeImpl &im = *impl_;
  WindowState *w = im.window(window_id);
  if (!w) {
    done(404, "Content-Type: text/plain\r\n", "not found\n");
    return;
  }
  std::string path, query;
  if (!split_app_url(url, path, query)) {
    done(404, "Content-Type: text/plain\r\n", "not found\n");
    return;
  }
  constexpr std::string_view kIpc = "/__tureen/";
  if (path.compare(0, kIpc.size(), kIpc) != 0) {
    done(404, "Content-Type: text/plain\r\n", "not found\n");
    return;
  }
  std::string_view rest = std::string_view(path).substr(kIpc.size());
  auto responder = std::make_shared<SchemeResponder>();
  responder->finish = [done](int status, const char *mime, const char *h, const uint8_t *data, size_t len) {
    std::string out_headers;
    if (mime && *mime) out_headers += std::string("Content-Type: ") + mime + "\r\n";
    if (h) {
      std::string_view remaining(h);
      while (!remaining.empty()) {
        const auto nl = remaining.find('\n');
        auto line = remaining.substr(0, nl);
        while (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (!line.empty()) out_headers.append(line).append("\r\n");
        if (nl == std::string_view::npos) break;
        remaining.remove_prefix(nl + 1);
      }
    }
    std::string out_body;
    if (data && len) out_body.assign(reinterpret_cast<const char *>(data), len);
    done(status, out_headers, out_body);
  };
  responder->fail = [done](int status, const char *message) {
    std::string b = message ? message : "";
    b += "\n";
    done(status, "Content-Type: text/plain\r\n", b);
  };
  responder->on_drop = [done] { done(410, "Content-Type: text/plain\r\n", "window closed\n"); };
  SchemeRequestData exchange;
  exchange.method = method;
  exchange.dev_body = reinterpret_cast<const uint8_t *>(body.data());
  exchange.dev_body_len = body.size();
  exchange.responder = responder;
  constexpr std::string_view kStream = "stream/";
  if (rest == "call") im.scheme_call(*w, exchange, query);
  else if (rest == "upload") im.scheme_upload(*w, exchange, query);
  else if (rest.substr(0, kStream.size()) == kStream) im.scheme_stream(*w, exchange, rest.substr(kStream.size()), query);
  else responder->error(404, "not found");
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
  im.cancel_window_plugin_calls(w->id, code::kCancelled);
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
  // Navigation or reload: every call and stream of the old document ends.
  std::vector<std::shared_ptr<CallState>> calls;
  for (auto &kv : w->calls) calls.push_back(kv.second);
  for (auto &c : calls) {
    c->request_cancel();
    im.stats.cancelled++;
    im.finish(c, Result::error(code::kCancelled, "page navigated"));
  }
  im.cancel_window_plugin_calls(w->id, code::kCancelled);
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
