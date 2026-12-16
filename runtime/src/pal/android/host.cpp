// The Activity owns the main loop. The single native window lives from start
// to onDestroy; only post_main and the timer queue may cross threads.
#include <android/asset_manager_jni.h>
#include <jni.h>
#include <zstd.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <map>
#include <mutex>
#include <set>

#include "core_modules.h"
#include "manifest.h"
#include "pack.h"
#include "runtime.h"
#include "resource.h"

struct tureen_window {};
struct tureen_reply { jobject peer; };
struct tureen_scheme_request {
  std::string url, method;
  jobject response = nullptr;
};

namespace {
JavaVM *vm;
JNIEnv *ui;
jclass cls;
jobject activity;
tureen_pal_callbacks callbacks;
tureen_window window;
bool opened;
constexpr char kDevOrigin[] = "http://127.0.0.1:5173";
bool development;
std::unique_ptr<tureen::Runtime> runtime;
std::set<tureen_reply *> pending;
std::mutex queue_lock;
std::map<uint64_t, std::pair<tureen_main_fn, void *>> queue;
uint64_t serial;

jbyteArray bytes(std::string_view s) {
  auto b = ui->NewByteArray(static_cast<jsize>(s.size()));
  if (b && !s.empty()) ui->SetByteArrayRegion(b, 0, s.size(), reinterpret_cast<const jbyte *>(s.data()));
  return b;
}
std::string string(jbyteArray b) {
  std::string s(ui->GetArrayLength(b), '\0');
  ui->GetByteArrayRegion(b, 0, s.size(), reinterpret_cast<jbyte *>(s.data()));
  return s;
}
uint64_t schedule(uint32_t delay, tureen_main_fn fn, void *arg) {
  JNIEnv *env = nullptr;
  bool attached = vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6) == JNI_EDETACHED;
  if (attached && vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return 0;
  std::lock_guard<std::mutex> guard(queue_lock);
  uint64_t id = ++serial;
  queue.emplace(id, std::make_pair(fn, arg));
  auto method = env->GetStaticMethodID(cls, "schedule", "(JJ)Z");
  bool ok = env->CallStaticBooleanMethod(cls, method, static_cast<jlong>(id), static_cast<jlong>(delay));
  if (!ok) queue.erase(id);
  if (attached) vm->DetachCurrentThread();
  return ok ? id : 0;
}
bool owner(JNIEnv *env, jobject self) {
  return opened && env->IsSameObject(activity, self);
}
}  // namespace

#define JNI_HOST(type, name) extern "C" JNIEXPORT type JNICALL Java_dev_tureen_host_Host_##name

JNI_HOST(jboolean, start)(JNIEnv *env, jobject self, jobject manager, jboolean preview) {
  if (activity) return false;
  ui = env;
  env->GetJavaVM(&vm);
  if (!cls) cls = static_cast<jclass>(env->NewGlobalRef(env->GetObjectClass(self)));
  using Asset = std::shared_ptr<AAsset>;
  AAsset *raw = AAssetManager_open(AAssetManager_fromJava(env, manager), "app.tpak", AASSET_MODE_BUFFER);
  if (!raw) return false;
  Asset asset(raw, AAsset_close);
  if (!AAsset_getLength64(asset.get()) || AAsset_getLength64(asset.get()) > (512ll << 20)) return false;
  auto buf = static_cast<const char *>(AAsset_getBuffer(asset.get()));
  if (!buf) return false;
  std::string error;
  auto pack = tureen::pack::parse({buf, static_cast<size_t>(AAsset_getLength64(asset.get()))}, error);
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
    opts.url = "tureen://app" + m->windows[0].url;
  }
  if (development) {
    if (!runtime->set_dev_origin(kDevOrigin)) return false;
    opts.url.replace(0, strlen("tureen://app"), kDevOrigin);
  }
  activity = env->NewGlobalRef(self);
  return runtime->init() == TUREEN_OK && runtime->open_window(opts).has_value();
}

JNI_HOST(void, stop)(JNIEnv *env, jobject self) {
  if (!activity || !env->IsSameObject(self, activity)) return;
  if (opened) callbacks.on_close(callbacks.ctx, &window);
  opened = false;
  for (auto *r : pending) { env->DeleteGlobalRef(r->peer); delete r; }
  pending.clear();
  runtime.reset();
  env->DeleteGlobalRef(activity);
  activity = nullptr;
}
JNI_HOST(void, dispatch)(JNIEnv *, jclass, jlong id) {
  std::pair<tureen_main_fn, void *> task;
  {
    std::lock_guard<std::mutex> guard(queue_lock);
    auto it = queue.find(id);
    if (it == queue.end()) return;
    task = it->second;
    queue.erase(it);
  }
  task.first(task.second);
}
JNI_HOST(void, document)(JNIEnv *env, jobject self) {
  if (owner(env, self)) callbacks.on_document(callbacks.ctx, &window);
}
JNI_HOST(void, message)(JNIEnv *env, jobject self, jbyteArray data, jobject target) {
  if (!owner(env, self)) return;
  auto s = string(data);
  auto *r = new tureen_reply{env->NewGlobalRef(target)};
  pending.insert(r);
  callbacks.on_message(callbacks.ctx, &window, development ? kDevOrigin : "tureen://app",
                       reinterpret_cast<const uint8_t *>(s.data()), s.size(), r);
}
JNI_HOST(jobject, resource)(JNIEnv *env, jobject self, jbyteArray url, jbyteArray method) {
  if (!owner(env, self)) return nullptr;
  tureen_scheme_request req{string(url), string(method)};
  // Android does not authenticate a subresource's initiating frame. Never
  // route it to a privileged endpoint, even for requests with no body.
  if (!tureen::android::public_asset(req.url))
    tureen_pal_scheme_fail(&req, 403, "reserved resource");
  else
    callbacks.on_scheme(callbacks.ctx, &window, &req);
  return req.response;
}

tureen_status tureen_pal_init(const tureen_pal_callbacks *cb) { callbacks = *cb; return TUREEN_OK; }
tureen_status tureen_pal_scheme_register(const char *s) { return !strcmp(s, "tureen") ? TUREEN_OK : TUREEN_UNSUPPORTED; }
int tureen_pal_run() { return -1; } // Activity-driven, no nested loop
void tureen_pal_quit(int) {
  if (activity) ui->CallVoidMethod(activity, ui->GetMethodID(cls, "finish", "()V"));
}
tureen_status tureen_pal_post_main(tureen_main_fn fn, void *arg) {
  return schedule(0, fn, arg) ? TUREEN_OK : TUREEN_ERROR;
}
uint64_t tureen_pal_timer_start(uint32_t ms, tureen_main_fn fn, void *arg) { return schedule(ms, fn, arg); }
void tureen_pal_timer_cancel(uint64_t timer) {
  std::lock_guard<std::mutex> guard(queue_lock);
  if (queue.erase(timer))
    ui->CallStaticVoidMethod(cls, ui->GetStaticMethodID(cls, "cancel", "(J)V"), static_cast<jlong>(timer));
}
int64_t tureen_pal_now_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
tureen_status tureen_pal_window_create(const tureen_window_desc *d, tureen_window **out) {
  std::string prefix = std::string(development ? kDevOrigin : "tureen://app") + "/";
  if (opened || strncmp(d->url, prefix.c_str(), prefix.size())) return TUREEN_UNSUPPORTED;
  // Desktop window chrome has no meaning for one full-screen activity.
  if (d->title_bar_style != TUREEN_TITLE_BAR_VISIBLE || d->hidden_title || d->theme != TUREEN_THEME_SYSTEM ||
      d->min_width > 0 || d->min_height > 0 || (d->background_color && *d->background_color) ||
      d->has_traffic_light_position)
    return TUREEN_UNSUPPORTED;
  ui->CallVoidMethod(activity, ui->GetMethodID(cls, "open", "([B[B)V"), bytes(d->url), bytes({d->init_js,d->init_js_len}));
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
  return ui->CallBooleanMethod(activity, ui->GetMethodID(cls, "event", "([B)Z"),
                               bytes({reinterpret_cast<const char *>(s),n})) ? TUREEN_OK : TUREEN_ERROR;
}
tureen_status tureen_pal_reply(tureen_reply *r, const uint8_t *s, size_t n) {
  if (!pending.erase(r)) return TUREEN_ERROR;
  ui->CallVoidMethod(r->peer, ui->GetMethodID(ui->GetObjectClass(r->peer), "send", "([B)V"),
                     bytes({reinterpret_cast<const char *>(s),n}));
  ui->DeleteGlobalRef(r->peer);
  delete r;
  return ui->ExceptionCheck() ? TUREEN_ERROR : TUREEN_OK;
}
const char *tureen_pal_scheme_url(tureen_scheme_request *r) { return r->url.c_str(); }
const char *tureen_pal_scheme_method(tureen_scheme_request *r) { return r->method.c_str(); }
const char *tureen_pal_scheme_header(tureen_scheme_request *, const char *) { return nullptr; }
tureen_status tureen_pal_scheme_body(tureen_scheme_request *, const uint8_t **, size_t *) { return TUREEN_UNSUPPORTED; }
tureen_status tureen_pal_scheme_finish(tureen_scheme_request *r, int status, const char *mime, const char *headers,
                                       const uint8_t *data, size_t len) {
  r->response = ui->CallStaticObjectMethod(cls, ui->GetStaticMethodID(cls, "response",
      "(I[B[B[B)Landroid/webkit/WebResourceResponse;"), status, bytes(mime), bytes(headers ? headers : ""),
      bytes({reinterpret_cast<const char *>(data), len}));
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
  if (length > static_cast<uint64_t>(static_cast<size_t>(-1))) {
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
  return tureen_pal_scheme_finish(r, status, "text/plain", nullptr, reinterpret_cast<const uint8_t *>(why), strlen(why));
}
