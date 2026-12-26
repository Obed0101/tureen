// The Activity owns the main loop. The single native window lives from start
// to onDestroy; only post_main and the timer queue may cross threads.
#include <android/asset_manager_jni.h>
#include <jni.h>
#include <zstd.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include "../post_main.h"
#include "../../safety/sync.h"
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include "../../safety/unsafe.h"
#include "core_modules.h"
#include "manifest.h"
#include "pack.h"
#include "runtime.h"
#include "resource.h"

namespace tureen::android::jni {

JavaVM *vm;

// The JNIEnv of the calling thread, or null if it is not attached.
inline JNIEnv *thread_env() {
  JNIEnv *env = nullptr;
  if (!vm || vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6) != JNI_OK) return nullptr;
  return env;
}

// A local reference, deleted when it goes out of scope. The local reference
// table of a native frame is limited, and code that makes many calls in one
// frame (a burst of replies) would otherwise fill it.
template <class T>
class LocalRef {
 public:
  LocalRef() = default;
  LocalRef(JNIEnv *env, T ref) noexcept : env_(env), ref_(ref) {}
  LocalRef(LocalRef &&o) noexcept : env_(o.env_), ref_(std::exchange(o.ref_, nullptr)) {}
  LocalRef &operator=(LocalRef &&o) noexcept {
    if (this != &o) {
      reset();
      env_ = o.env_;
      ref_ = std::exchange(o.ref_, nullptr);
    }
    return *this;
  }
  LocalRef(const LocalRef &) = delete;
  LocalRef &operator=(const LocalRef &) = delete;
  ~LocalRef() { reset(); }

  T get() const noexcept { return ref_; }
  void reset() noexcept {
    if (ref_ && env_) env_->DeleteLocalRef(ref_);
    ref_ = nullptr;
  }

 private:
  JNIEnv *env_ = nullptr;
  T ref_ = nullptr;
};

// A global reference, deleted when it goes out of scope. Deleting needs an
// attached thread; on a thread that is not attached the reference is kept
// (a leak, never a crash).
class GlobalRef {
 public:
  GlobalRef() = default;
  GlobalRef(JNIEnv *env, jobject local) : ref_(env && local ? env->NewGlobalRef(local) : nullptr) {}
  GlobalRef(GlobalRef &&o) noexcept : ref_(std::exchange(o.ref_, nullptr)) {}
  GlobalRef &operator=(GlobalRef &&o) noexcept {
    if (this != &o) {
      reset();
      ref_ = std::exchange(o.ref_, nullptr);
    }
    return *this;
  }
  GlobalRef(const GlobalRef &) = delete;
  GlobalRef &operator=(const GlobalRef &) = delete;
  ~GlobalRef() { reset(); }

  jobject get() const noexcept { return ref_; }
  explicit operator bool() const noexcept { return ref_ != nullptr; }
  void reset() noexcept {
    if (ref_)
      if (JNIEnv *env = thread_env()) env->DeleteGlobalRef(ref_);
    ref_ = nullptr;
  }

 private:
  jobject ref_ = nullptr;
};

// Attaches the calling thread to the VM for this scope if it was not
// attached, and detaches it again on every path. get() is null on failure.
class AttachedEnv {
 public:
  AttachedEnv() {
    if (!vm) return;
    jint got = vm->GetEnv(reinterpret_cast<void **>(&env_), JNI_VERSION_1_6);
    if (got == JNI_EDETACHED) {
      env_ = nullptr;
      attached_ = vm->AttachCurrentThread(&env_, nullptr) == JNI_OK;
      if (!attached_) env_ = nullptr;
    } else if (got != JNI_OK) {
      env_ = nullptr;
    }
  }
  AttachedEnv(const AttachedEnv &) = delete;
  AttachedEnv &operator=(const AttachedEnv &) = delete;
  ~AttachedEnv() {
    if (attached_) vm->DetachCurrentThread();
  }
  JNIEnv *get() const noexcept { return env_; }

 private:
  JNIEnv *env_ = nullptr;
  bool attached_ = false;
};

// Bytes passed through the C ABI as a pointer and a length. nullopt for a
// null pointer with a nonzero length.
template <class C>
std::optional<std::string_view> abi_bytes(const C *p, size_t n) {
  static_assert(sizeof(C) == 1 && std::is_integral_v<C>, "byte types only");
  if (n == 0) return std::string_view();
  if (p == nullptr) return std::nullopt;
  // SAFETY: the callers of the PAL (include/tureen/pal.h) and the asset
  // manager pass a pointer to n valid bytes that stay valid while the view
  // is in use: during the call for the PAL, for the asset's life for the
  // asset buffer. char may alias any byte type.
  TUREEN_UNSAFE_BEGIN("pointer and length from the C ABI");
  return std::string_view(reinterpret_cast<const char *>(p), n);
  TUREEN_UNSAFE_END();
}

// A Java byte[] with the bytes of s, or null if s does not fit in one.
inline LocalRef<jbyteArray> bytes(JNIEnv *env, std::string_view s) {
  if (s.size() > static_cast<size_t>(std::numeric_limits<jsize>::max())) return {};
  const auto n = static_cast<jsize>(s.size());
  LocalRef<jbyteArray> b(env, env->NewByteArray(n));
  if (b.get() && n > 0) env->SetByteArrayRegion(b.get(), 0, n, reinterpret_cast<const jbyte *>(s.data()));
  return b;
}

// The bytes of a Java byte[]; empty for null.
inline std::string read_bytes(JNIEnv *env, jbyteArray b) {
  if (!b) return {};
  const jsize n = env->GetArrayLength(b);
  if (n <= 0) return {};
  std::string s(static_cast<size_t>(n), '\0');
  env->GetByteArrayRegion(b, 0, n, reinterpret_cast<jbyte *>(s.data()));
  return s;
}

}  // namespace tureen::android::jni

using tureen::android::jni::abi_bytes;
using tureen::android::jni::bytes;
using tureen::android::jni::GlobalRef;
using tureen::android::jni::LocalRef;
using tureen::android::jni::read_bytes;
using tureen::android::jni::vm;

struct tureen_window {};
struct tureen_reply {
  GlobalRef peer;
};
struct tureen_scheme_request {
  std::string url, method;
  // A local reference that resource() returns to Java.
  jobject response = nullptr;
};

namespace {
JNIEnv *ui;
// A global reference for the life of the process: the class stays loaded
// while this library is, and other threads may still schedule work at exit.
jclass cls;
GlobalRef activity;
tureen_pal_callbacks callbacks;
tureen_window window;
bool opened;
constexpr char kAppOrigin[] = "tureen://app";
constexpr char kDevOrigin[] = "http://127.0.0.1:5173";
bool development;
std::unique_ptr<tureen::Runtime> runtime;
// Replies the runtime has not sent yet. The runtime holds the raw pointer
// only as a key; tureen_pal_reply checks it here before any use.
tureen::android::PendingReplies<tureen_reply> pending;
tureen::safety::Mutex queue_lock;
using Task = std::function<void()>;
std::map<uint64_t, Task> queue TUREEN_GUARDED_BY(queue_lock);
uint64_t serial TUREEN_GUARDED_BY(queue_lock) = 0;

const uint8_t *abi_data(std::string_view s) { return reinterpret_cast<const uint8_t *>(s.data()); }

uint64_t schedule(uint32_t delay, Task task) {
  tureen::android::jni::AttachedEnv attached;
  JNIEnv *env = attached.get();
  if (!env) return 0;
  uint64_t id;
  {
    tureen::safety::MutexLock guard(queue_lock);
    if (serial == static_cast<uint64_t>(std::numeric_limits<jlong>::max())) return 0;
    id = ++serial;
    queue.emplace(id, std::move(task));
  }
  auto method = env->GetStaticMethodID(cls, "schedule", "(JJ)Z");
  bool ok = method && env->CallStaticBooleanMethod(cls, method, static_cast<jlong>(id), static_cast<jlong>(delay));
  if (!ok) {
    tureen::safety::MutexLock guard(queue_lock);
    auto entry = queue.extract(id);
    if (entry) task = std::move(entry.mapped());
  }
  return ok ? id : 0;
}
bool owner(JNIEnv *env, jobject self) {
  return opened && env->IsSameObject(activity.get(), self);
}
}  // namespace

#define JNI_HOST(type, name) extern "C" JNIEXPORT type JNICALL Java_dev_tureen_host_Host_##name

JNI_HOST(jboolean, start)(JNIEnv *env, jobject self, jobject manager, jboolean preview) {
  if (activity) return false;
  ui = env;
  if (!vm && env->GetJavaVM(&vm) != JNI_OK) return false;
  if (!cls) {
    LocalRef<jclass> local(env, env->GetObjectClass(self));
    if (!local.get()) return false;
    cls = static_cast<jclass>(env->NewGlobalRef(local.get()));
    if (!cls) return false;
  }
  using Asset = std::shared_ptr<AAsset>;
  auto *assets = manager ? AAssetManager_fromJava(env, manager) : nullptr;
  if (!assets) return false;
  AAsset *raw = AAssetManager_open(assets, "app.tpak", AASSET_MODE_BUFFER);
  if (!raw) return false;
  Asset asset(raw, AAsset_close);
  const auto length = AAsset_getLength64(asset.get());
  if (length <= 0 || length > (512ll << 20)) return false;
  // The buffer belongs to the asset, which the asset callback below keeps.
  std::optional<std::string_view> buf =
      abi_bytes(static_cast<const char *>(AAsset_getBuffer(asset.get())), static_cast<size_t>(length));
  if (!buf || buf->empty()) return false;
  std::string error;
  auto pack = tureen::pack::parse(*buf, error);
  if (!pack) return false;
  auto m = tureen::parse_manifest(pack->manifest, error);
  if (!m || m->windows.size() > 1 || !m->modules.is_null()) return false;
  runtime = std::make_unique<tureen::Runtime>();
  tureen::AppDirs dirs;
  tureen::policy::Policy policy;
  development = preview;
  // A loopback server reached through adb reverse is not a paired peer.
  // Never grant it the packed application's native permissions.
  if (!development) policy.capabilities = m->capabilities;
  runtime->set_policy(std::move(policy));
  if (m->csp) runtime->set_csp(*m->csp);
  tureen::register_core_modules(*runtime, m->app, dirs);
  runtime->set_assets([asset, pack = std::move(*pack), decoded = std::string()](std::string_view path) mutable
                      -> std::optional<tureen::AssetFile> {
    if (path.empty() || path.front() != '/') return {};
    auto e = pack.find(path.substr(1));
    if (!e) return {};
    auto in = pack.stored(*e);
    if (e->encoding == tureen::pack::Encoding::Stored) return tureen::AssetFile{in, {}};
    decoded.resize(e->size);
    if (ZSTD_decompress(decoded.data(), decoded.size(), in.data(), in.size()) != e->size) return {};
    return tureen::AssetFile{decoded, {}};
  });
  tureen::WindowOptions opts;
  if (!m->windows.empty()) {
    opts.label = m->windows[0].label;
    opts.url = kAppOrigin + m->windows[0].url;
  }
  if (development) {
    if (!runtime->set_dev_origin(kDevOrigin)) {
      runtime.reset();
      return false;
    }
    opts.url.replace(0, std::string_view(kAppOrigin).size(), kDevOrigin);
  }
  activity = GlobalRef(env, self);
  if (activity && runtime->init() == TUREEN_OK && runtime->open_window(opts).has_value()) return true;
  runtime.reset();
  activity.reset();
  return false;
}

JNI_HOST(void, stop)(JNIEnv *env, jobject self) {
  if (!activity || !env->IsSameObject(self, activity.get())) return;
  if (opened) callbacks.on_close(callbacks.ctx, &window);
  opened = false;
  pending.clear();  // deletes the global references of unsent replies
  runtime.reset();
  activity.reset();
}
JNI_HOST(void, dispatch)(JNIEnv *, jclass, jlong id) {
  Task task;
  {
    tureen::safety::MutexLock guard(queue_lock);
    auto it = queue.find(static_cast<uint64_t>(id));
    if (it == queue.end()) return;
    task = std::move(it->second);
    queue.erase(it);
  }
  if (task) task();
}
JNI_HOST(void, document)(JNIEnv *env, jobject self) {
  if (owner(env, self)) callbacks.on_document(callbacks.ctx, &window);
}
JNI_HOST(void, message)(JNIEnv *env, jobject self, jbyteArray data, jobject target) {
  if (!owner(env, self)) return;
  auto s = read_bytes(env, data);
  auto reply = std::make_unique<tureen_reply>();
  reply->peer = GlobalRef(env, target);
  if (!reply->peer) return;
  tureen_reply *r = pending.add(std::move(reply));
  if (!r) return;
  callbacks.on_message(callbacks.ctx, &window, development ? kDevOrigin : kAppOrigin, abi_data(s), s.size(), r);
}
JNI_HOST(jobject, resource)(JNIEnv *env, jobject self, jbyteArray url, jbyteArray method) {
  if (!owner(env, self)) return nullptr;
  tureen_scheme_request req{read_bytes(env, url), read_bytes(env, method)};
  // Android does not authenticate a subresource's initiating frame. Never
  // route it to a privileged endpoint, even for requests with no body.
  if (!tureen::android::public_asset(req.url))
    tureen_pal_scheme_fail(&req, 403, "reserved resource");
  else
    callbacks.on_scheme(callbacks.ctx, &window, &req);
  return req.response;
}

tureen_status tureen_pal_init(const tureen_pal_callbacks *cb) { callbacks = *cb; return TUREEN_OK; }
tureen_status tureen_pal_scheme_register(const char *s) {
  return std::string_view(s ? s : "") == "tureen" ? TUREEN_OK : TUREEN_UNSUPPORTED;
}
int tureen_pal_run() { return -1; } // Activity-driven, no nested loop
void tureen_pal_quit(int) {
  if (activity) ui->CallVoidMethod(activity.get(), ui->GetMethodID(cls, "finish", "()V"));
}
bool tureen::pal::post_owned(std::function<void()> call) {
  return call && schedule(0, std::move(call)) != 0;
}
tureen_status tureen_pal_post_main(tureen_main_fn fn, void *arg) {
  if (!fn) return TUREEN_INVALID_ARGUMENT;
  return tureen::pal::post_owned([fn, arg] { fn(arg); }) ? TUREEN_OK : TUREEN_ERROR;
}
uint64_t tureen_pal_timer_start(uint32_t ms, tureen_main_fn fn, void *arg) {
  return fn ? schedule(ms, [fn, arg] { fn(arg); }) : 0;
}
void tureen_pal_timer_cancel(uint64_t timer) {
  Task discarded;
  {
    tureen::safety::MutexLock guard(queue_lock);
    auto entry = queue.extract(timer);
    if (!entry) return;
    discarded = std::move(entry.mapped());
  }
  ui->CallStaticVoidMethod(cls, ui->GetStaticMethodID(cls, "cancel", "(J)V"), static_cast<jlong>(timer));
}
int64_t tureen_pal_now_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
tureen_status tureen_pal_window_create(const tureen_window_desc *d, tureen_window **out) {
  std::string prefix = std::string(development ? kDevOrigin : kAppOrigin) + "/";
  const std::string_view url = d->url ? d->url : "";
  if (opened || url.substr(0, prefix.size()) != prefix) return TUREEN_UNSUPPORTED;
  // Desktop window chrome has no meaning for one full-screen activity.
  if (d->title_bar_style != TUREEN_TITLE_BAR_VISIBLE || d->hidden_title || d->theme != TUREEN_THEME_SYSTEM ||
      d->min_width > 0 || d->min_height > 0 || (d->background_color && *d->background_color) ||
      d->has_traffic_light_position)
    return TUREEN_UNSUPPORTED;
  std::optional<std::string_view> js = abi_bytes(d->init_js, d->init_js_len);
  if (!js) return TUREEN_INVALID_ARGUMENT;
  auto url_bytes = bytes(ui, url);
  if (!url_bytes.get()) return TUREEN_ERROR;
  auto js_bytes = bytes(ui, *js);
  if (!js_bytes.get()) return TUREEN_ERROR;
  auto open = ui->GetMethodID(cls, "open", "([B[B)V");
  if (!open) return TUREEN_ERROR;
  ui->CallVoidMethod(activity.get(), open, url_bytes.get(), js_bytes.get());
  if (ui->ExceptionCheck()) return TUREEN_ERROR;
  opened = true;
  *out = &window;
  return TUREEN_OK;
}
tureen_status tureen_pal_window_close(tureen_window *) { tureen_pal_quit(0); return TUREEN_OK; }
tureen_status tureen_pal_window_set_title(tureen_window *, const char *) { return TUREEN_UNSUPPORTED; }
tureen_status tureen_pal_window_set_size(tureen_window *, int, int) { return TUREEN_UNSUPPORTED; }
tureen_status tureen_pal_window_set_theme(tureen_window *, int) { return TUREEN_UNSUPPORTED; }
tureen_status tureen_pal_window_get_size(tureen_window *, int *, int *) { return TUREEN_UNSUPPORTED; }
tureen_status tureen_pal_window_focus(tureen_window *) { return TUREEN_UNSUPPORTED; }
// One full-screen WebView: it cannot be hidden (window.show and window.hide
// are desktop operations).
tureen_status tureen_pal_window_set_visible(tureen_window *, int) { return TUREEN_UNSUPPORTED; }
// Window chrome and state (P5a) are desktop features.
tureen_status tureen_pal_window_get_position(tureen_window *, int *, int *) { return TUREEN_UNSUPPORTED; }
tureen_status tureen_pal_window_set_position(tureen_window *, int, int) { return TUREEN_UNSUPPORTED; }
// Window dragging (P5b) has no native title bar on Android.
tureen_status tureen_pal_window_start_drag(tureen_window *) { return TUREEN_UNSUPPORTED; }
tureen_status tureen_pal_window_set_maximized(tureen_window *, int) { return TUREEN_UNSUPPORTED; }
tureen_status tureen_pal_window_get_maximized(tureen_window *, int *) { return TUREEN_UNSUPPORTED; }
tureen_status tureen_pal_window_get_fullscreen(tureen_window *, int *) { return TUREEN_UNSUPPORTED; }
tureen_status tureen_pal_window_get_decorations(tureen_window *, int *decorations) {
  if (decorations) *decorations = 0;
  return TUREEN_OK;
}
tureen_status tureen_pal_screen_work_area(int, int, int, int, int *, int *, int *, int *) {
  return TUREEN_UNSUPPORTED;
}
tureen_status tureen_pal_window_snapshot(tureen_window *, tureen_snapshot_done, void *) { return TUREEN_UNSUPPORTED; }
const char *tureen_pal_webview_version() { return "Android System WebView"; }
tureen_status tureen_pal_webview_eval(tureen_window *, const char *, size_t) {
  return TUREEN_UNSUPPORTED;
}
tureen_status tureen_pal_webview_post(tureen_window *, const uint8_t *s, size_t n) {
  std::optional<std::string_view> body = abi_bytes(s, n);
  if (!body || !activity) return TUREEN_ERROR;
  LocalRef<jbyteArray> payload = bytes(ui, *body);
  if (!payload.get()) return TUREEN_ERROR;
  auto event = ui->GetMethodID(cls, "event", "([B)Z");
  return event && ui->CallBooleanMethod(activity.get(), event, payload.get()) ? TUREEN_OK : TUREEN_ERROR;
}
tureen_status tureen_pal_reply(tureen_reply *r, const uint8_t *s, size_t n) {
  auto reply = pending.take(r);
  if (!reply) return TUREEN_ERROR;
  std::optional<std::string_view> body = abi_bytes(s, n);
  if (!body) return TUREEN_ERROR;
  jobject peer = reply->peer.get();
  LocalRef<jclass> type(ui, ui->GetObjectClass(peer));
  if (!type.get()) return TUREEN_ERROR;
  LocalRef<jbyteArray> payload = bytes(ui, *body);
  if (!payload.get()) return TUREEN_ERROR;
  auto send = ui->GetMethodID(type.get(), "send", "([B)V");
  if (!send) return TUREEN_ERROR;
  ui->CallVoidMethod(peer, send, payload.get());
  return ui->ExceptionCheck() ? TUREEN_ERROR : TUREEN_OK;
}
const char *tureen_pal_scheme_url(tureen_scheme_request *r) { return r->url.c_str(); }
const char *tureen_pal_scheme_method(tureen_scheme_request *r) { return r->method.c_str(); }
const char *tureen_pal_scheme_header(tureen_scheme_request *, const char *) { return nullptr; }
tureen_status tureen_pal_scheme_body(tureen_scheme_request *, const uint8_t **, size_t *) { return TUREEN_UNSUPPORTED; }
tureen_status tureen_pal_scheme_finish(tureen_scheme_request *r, int status, const char *mime, const char *headers,
                                       const uint8_t *data, size_t len) {
  std::optional<std::string_view> body = abi_bytes(data, len);
  if (!body) return TUREEN_ERROR;
  auto mime_bytes = bytes(ui, mime ? mime : "");
  if (!mime_bytes.get()) return TUREEN_ERROR;
  auto header_bytes = bytes(ui, headers ? headers : "");
  if (!header_bytes.get()) return TUREEN_ERROR;
  auto body_bytes = bytes(ui, *body);
  if (!body_bytes.get()) return TUREEN_ERROR;
  auto response = ui->GetStaticMethodID(cls, "response", "(I[B[B[B)Landroid/webkit/WebResourceResponse;");
  if (!response) return TUREEN_ERROR;
  // A second finish replaces the first response; its reference goes.
  if (r->response) ui->DeleteLocalRef(r->response);
  r->response = ui->CallStaticObjectMethod(cls, response, status, mime_bytes.get(), header_bytes.get(), body_bytes.get());
  return r->response ? TUREEN_OK : TUREEN_ERROR;
}

tureen_status tureen_pal_scheme_finish_stream(tureen_scheme_request *r, int status, const char *mime,
                                              const char *headers, uint64_t length, tureen_scheme_read read,
                                              void *ctx, tureen_scheme_release release) {
  if (!release) return TUREEN_INVALID_ARGUMENT;
  if (!r || !read) {
    release(ctx);
    return TUREEN_INVALID_ARGUMENT;
  }
  std::string body;
  if (length > static_cast<uint64_t>(std::numeric_limits<jsize>::max())) {
    release(ctx);
    return TUREEN_ERROR;
  }
  body.resize(static_cast<size_t>(length));
  uint64_t off = 0;
  bool ok = true;
  while (off < length) {
    size_t want = static_cast<size_t>(std::min<uint64_t>(1u << 20, length - off));
    size_t got = read(ctx, off, reinterpret_cast<uint8_t *>(&body[static_cast<size_t>(off)]), want);
    if (!got || got > want) {
      ok = false;
      break;
    }
    off += got;
  }
  release(ctx);
  if (!ok) return TUREEN_ERROR;
  return tureen_pal_scheme_finish(r, status, mime, headers, reinterpret_cast<const uint8_t *>(body.data()),
                                  body.size());
}
tureen_status tureen_pal_scheme_fail(tureen_scheme_request *r, int status, const char *why) {
  const std::string_view text = why ? why : "";
  return tureen_pal_scheme_finish(r, status, "text/plain", nullptr, abi_data(text), text.size());
}
