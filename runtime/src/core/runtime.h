// Tureen runtime core: windows, IPC bridge, custom scheme, task pool.
// Implements specs/core/IPC.md on top of the PAL (include/tureen/pal.h).
// All public methods run on the main thread unless marked thread-safe.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "json.h"
#include "policy.h"
#include "tureen/pal.h"

namespace tureen {

// Stable error codes (specs/core/API_DESIGN.md#errors).
namespace code {
inline constexpr const char *kPermissionDenied = "E_PERMISSION_DENIED";
inline constexpr const char *kInvalidArgument = "E_INVALID_ARGUMENT";
inline constexpr const char *kNotFound = "E_NOT_FOUND";
inline constexpr const char *kAlreadyExists = "E_ALREADY_EXISTS";
inline constexpr const char *kUnsupported = "E_UNSUPPORTED";
inline constexpr const char *kCancelled = "E_CANCELLED";
inline constexpr const char *kTimeout = "E_TIMEOUT";
inline constexpr const char *kLimit = "E_LIMIT";
inline constexpr const char *kIo = "E_IO";
inline constexpr const char *kNetwork = "E_NETWORK";
inline constexpr const char *kBusy = "E_BUSY";
inline constexpr const char *kSignature = "E_SIGNATURE";
inline constexpr const char *kInternal = "E_INTERNAL";
}  // namespace code

// Limits from specs/core/IPC.md#limits-defaults-configurable-in-the-manifest.
struct Limits {
  size_t message_bytes = 1u << 20;
  size_t binary_bytes = 256u << 20;
  size_t inflight_calls = 1024;
  size_t open_streams = 64;
  int json_depth = 64;
  uint32_t event_rate = 1000;  // per event name per second before coalescing
  uint32_t default_timeout_ms = 30000;
  uint32_t max_timeout_ms = 3600000;
  uint32_t stream_chunk = 64u << 10;
  uint32_t stream_window = 4;
  uint32_t stream_idle_ms = 60000;
  size_t pool_threads = 4;
  size_t pool_queue = 1024;
};

// The outcome of a call: a JSON value, raw bytes, or an error.
struct Result {
  enum class Kind : uint8_t { Value, Bytes, Error } kind = Kind::Value;
  json::Value value;
  std::string bytes;
  std::string code;
  std::string message;
  json::Value details;  // errors only; structured, never secrets

  static Result ok(json::Value v = json::Value()) {
    Result r;
    r.value = std::move(v);
    return r;
  }
  static Result binary(std::string b) {
    Result r;
    r.kind = Kind::Bytes;
    r.bytes = std::move(b);
    return r;
  }
  static Result error(std::string c, std::string m = {}, json::Value details = json::Value()) {
    Result r;
    r.kind = Kind::Error;
    r.code = std::move(c);
    r.message = std::move(m);
    r.details = std::move(details);
    return r;
  }
  bool is_error() const { return kind == Kind::Error; }
};

class Runtime;
struct CallState;
struct RuntimeImpl;

// A cancellation flag shared with handlers. Thread-safe.
class CancelToken {
 public:
  bool cancelled() const { return flag_ && flag_->load(std::memory_order_acquire); }
  explicit CancelToken(std::shared_ptr<std::atomic<bool>> f = nullptr) : flag_(std::move(f)) {}

 private:
  std::shared_ptr<std::atomic<bool>> flag_;
};

// Handed to an operation handler. A handler responds exactly once through
// respond(); extra responses and responses after cancellation are dropped.
// respond() is thread-safe: from another thread it posts to the main thread.
class Responder {
 public:
  void respond(Result r) const;
  bool valid() const { return static_cast<bool>(call_); }
  // Thread-safe: true once the page cancelled the call or it timed out.
  bool cancelled() const;
  // Register on the main thread for asynchronous native operations.
  void on_cancel(std::function<void()> fn) const;

 private:
  std::shared_ptr<CallState> call_;
  RuntimeImpl *im_ = nullptr;
  std::weak_ptr<int> lifetime_;
  friend struct RuntimeImpl;
};

struct Request {
  const json::Value &args;   // always an object
  std::string_view body;     // bytes sent over the byte channel, or empty
  uint64_t window_id;
  CancelToken cancel;
  Responder responder;       // keep a copy to respond later
};

using Handler = std::function<void(Request &)>;

struct OpOptions {
  bool blocking = false;     // run on the task pool, never on the main thread
  uint32_t timeout_ms = 0;   // 0: Limits::default_timeout_ms
};

// Produces the chunks of a native → JS stream. Called on the task pool, one
// chunk at a time, in order. Write up to `max` bytes to `out`; set `last`
// on the final chunk. Return false to fail the stream.
using StreamProducer = std::function<bool(std::string &out, size_t max, bool &last, const CancelToken &)>;

// Optional app-level check that runs after the policy engine allowed a call.
// The default allows every call.
using Authorizer = std::function<bool(uint64_t window_id, std::string_view op)>;

struct AssetFile {
  std::string_view data;
  std::string_view mime;
};
using AssetLookup = std::function<std::optional<AssetFile>(std::string_view path)>;

struct Stats {  // counters for tests and leak checks
  uint64_t calls_started = 0, calls_finished = 0, late_dropped = 0;
  uint64_t cancelled = 0, timed_out = 0, limit_rejects = 0, invalid = 0, denied = 0;
  uint64_t streams_opened = 0, streams_closed = 0, credit_violations = 0;
  uint64_t events_sent = 0, events_coalesced = 0;
  size_t calls_alive = 0, streams_alive = 0, windows_alive = 0, tasks_alive = 0;
};

struct WindowOptions {
  std::string label;  // unique; empty: "main" for the first window, else "window-<id>"
  std::string title = "Tureen";
  int width = 800, height = 600;
  std::string url = "tureen://app/index.html";
  bool devtools = false;
  bool visible = true;  // false: opened hidden, shown by set_window_visible or focus_window
  void (*initial_load)(int ok) = nullptr;
};

struct WindowInfo {
  uint64_t id = 0;
  std::string label, title;
  int width = 0, height = 0;
  bool visible = true;  // as last set by the app (open, show, hide, focus)
};

// A path (or other scope value) that a user picked, for one window
// (specs/security/SECURITY_MODEL.md, rule 3: session scopes).
struct SessionGrant {
  uint64_t id = 0;
  std::string permission, scope, value;
  bool tree = false;  // also everything below `value`
};

class TaskPool;

class Runtime {
 public:
  explicit Runtime(Limits limits = {});
  ~Runtime();
  // Main-loop callbacks held by a platform singleton can outlive the host.
  std::weak_ptr<void> lifetime() const;
  Runtime(const Runtime &) = delete;
  Runtime &operator=(const Runtime &) = delete;

  // ---- setup (before run) ----
  void register_op(std::string name, OpOptions opts, Handler h);
  // Sorted module prefixes from the handlers registered in this process.
  std::vector<std::string> registered_modules() const;
  void set_assets(AssetLookup lookup);
  void set_authorizer(Authorizer a);
  // Capabilities for operations with a spec (runtime/ops). Without a policy
  // every such operation is denied. Operations registered without a spec
  // (app commands) need no permission.
  void set_policy(policy::Policy p);
  const policy::Policy &policy() const;
  // Dev runtimes: denials carry the full decision trace in error details.
  void set_dev_mode(bool on);
  // Main-thread observer for redacted IPC metadata. Inactive outside dev mode.
  void set_dev_trace(std::function<void(json::Value)> observer);
  void set_csp(std::string csp);
  static const char *default_csp();
  // Native listener for events sent by pages.
  void on_event(std::string name, std::function<void(uint64_t window_id, const json::Value &)> fn);
  // Called once when the last window closes; default quits with code 0.
  void on_last_window_closed(std::function<void()> fn);

  // ---- running ----
  tureen_status init();  // registers callbacks and the scheme
  std::optional<uint64_t> open_window(const WindowOptions &opts);
  void close_window(uint64_t window_id);
  std::optional<uint64_t> window_by_label(std::string_view label) const;
  std::optional<WindowInfo> window_info(uint64_t window_id) const;
  std::vector<WindowInfo> windows() const;
  bool set_window_title(uint64_t window_id, const std::string &title);
  bool set_window_size(uint64_t window_id, int width, int height);
  bool focus_window(uint64_t window_id);
  bool set_window_visible(uint64_t window_id, bool visible);
  int run();
  void quit(int code);

  // ---- dev runtimes (Phase 4, specs/devloop/LIVE_RELOAD.md) ----
  // Accepts messages from, and navigation to, a dev server origin such as
  // "http://127.0.0.1:5173" as if it were the app origin. Only http on a
  // loopback host with a port is accepted; returns false otherwise.
  bool set_dev_origin(std::string origin);
  // Origin that app pages load from: the dev server origin when one is set,
  // else "tureen://app". Append a path checked with the "app-url" format.
  std::string page_origin() const;
  // Script appended to the page bridge in windows opened afterwards.
  void add_init_script(std::string js);
  // Document-start adapter around invoke, installed only by a test runtime.
  void set_test_invoke_adapter(std::string expression);
  bool eval_in_window(uint64_t window_id, const std::string &js);
  // PNG of the visible content; `done` runs once on the main thread.
  bool snapshot_window(uint64_t window_id, std::function<void(bool ok, std::string png)> done);

  // Send an event to one window (or all with window_id 0). Coalescible
  // events over the rate limit keep only the latest payload per second.
  void emit(uint64_t window_id, std::string_view name, const json::Value &payload, bool lossless = false);

  // Open a native → JS stream for a window. Returns the stream id that the
  // page reads with __tureen.stream(id). Fails with E_LIMIT over the limit.
  std::optional<uint64_t> open_stream(uint64_t window_id, StreamProducer producer, std::string mime = {});

  // ---- modules (Phase 6) ----
  // Checks `value` against scope `scope` (kind "path", "url" or "value") for
  // `permission` as if the window had passed it as the scope parameter.
  // Modules call it for values the runtime cannot see in the arguments: the
  // resolved target of a symlink, a second path, a path picked in a dialog.
  policy::Decision check_scope(uint64_t window_id, std::string_view permission, const char *scope, const char *kind,
                               std::string_view value, bool subtree = false) const;
  // The usual E_PERMISSION_DENIED result for a failed check_scope.
  Result denied(const policy::Decision &d) const;
  // Session grants: a scope value for one window and one permission, valid
  // until the window closes or the grant is revoked. They never grant a
  // permission the window lacks. Returns the grant id (0 if the window is gone).
  uint64_t add_session_grant(uint64_t window_id, std::string permission, std::string scope, std::string value,
                             bool tree);
  bool revoke_session_grant(uint64_t window_id, uint64_t grant_id);
  std::vector<SessionGrant> session_grants(uint64_t window_id) const;
  // Called on the main thread after a window closed (its calls are gone).
  void on_window_closed(std::function<void(uint64_t window_id)> fn);
  // The PAL window of a window id and back (nullptr / 0 if gone).
  tureen_window *native_window(uint64_t window_id) const;
  uint64_t window_id_of(tureen_window *w) const;
  // Runs fn on the task pool. Returns false if the queue is full.
  bool submit(std::function<void()> fn);
  // Any thread: runs fn on the main thread soon.
  static bool post_main(std::function<void()> fn);

  const Limits &limits() const { return limits_; }
  Stats stats() const;
  const std::string &bridge_js() const;

  // ---- PAL entry points (public for the C callbacks and for tests) ----
  void handle_message(tureen_window *w, const char *origin, const uint8_t *msg, size_t len, tureen_reply *reply);
  void handle_scheme(tureen_window *w, tureen_scheme_request *req);
  bool handle_navigate(tureen_window *w, const char *url);
  void handle_close(tureen_window *w);
  void handle_document(tureen_window *w);

 private:
  Limits limits_;
  std::unique_ptr<RuntimeImpl> impl_;
};

// Parses "a.b" operation names: 1–128 bytes, segments of [A-Za-z0-9_],
// starting with a letter, at least two segments.
bool valid_op_name(std::string_view op);
// Normalizes a URL path for the asset table. Returns nullopt for paths with
// "..", NUL, backslashes or bad percent escapes.
std::optional<std::string> normalize_asset_path(std::string_view path);
// Splits "tureen://app/x?y" into path and query. Returns false if the URL
// is not on the app origin.
bool split_app_url(std::string_view url, std::string &path, std::string &query);
// Returns the value of `key` in a query string (percent-decoded).
std::optional<std::string> query_param(std::string_view query, std::string_view key);
std::optional<std::string> percent_decode(std::string_view s);
const char *mime_for_path(std::string_view path);

}  // namespace tureen
