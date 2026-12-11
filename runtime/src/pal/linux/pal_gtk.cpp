// Linux PAL: GTK 3 + WebKitGTK (webkit2gtk-4.1, 2.40 or newer).
//  - message channel: script message handler with reply ("tureen")
//  - byte channel:    custom URI scheme with request bodies
//  - events:          webkit_web_view_evaluate_javascript
// No listening socket is opened (specs/core/IPC.md).
#include <gtk/gtk.h>
#include <libsoup/soup.h>
#include <webkit2/webkit2.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>

#include "tureen/pal.h"

struct tureen_reply {
  WebKitScriptMessageReply *reply;
  JSCValue *msg;  // keeps the JS context alive for the reply value
  tureen_window *w;
};

struct tureen_scheme_request {
  WebKitURISchemeRequest *req;
  tureen_window *w;
  std::string url, method;
  GBytes *body = nullptr;
  bool body_read = false;
  bool body_ok = true;
};

#include "pal_gtk_internal.h"

namespace {

tureen_pal_callbacks g_cb{};
bool g_inited = false;
std::atomic<bool> g_running{false};
std::atomic<bool> g_stopped{false};
int g_exit_code = 0;
std::string g_scheme;
std::set<tureen_window *> g_windows;
std::unordered_map<uint64_t, guint> g_timers;
uint64_t g_next_timer = 1;
constexpr size_t kMaxBody = (256u << 20) + 1;  // core rejects anything over the limit

std::string origin_of(const char *uri) {
  if (!uri) return {};
  std::string u(uri);
  size_t p = u.find("://");
  if (p == std::string::npos) return {};
  size_t end = u.find('/', p + 3);
  return end == std::string::npos ? u : u.substr(0, end);
}

void drop_reply(tureen_reply *r) {
  // Unanswered: WebKit rejects the page's promise when the reply is freed.
  webkit_script_message_reply_unref(r->reply);
  g_object_unref(r->msg);
  delete r;
}

void drop_request(tureen_scheme_request *r) {
  if (r->body) g_bytes_unref(r->body);
  g_object_unref(r->req);
  delete r;
}

gboolean on_message(WebKitUserContentManager *, JSCValue *v, WebKitScriptMessageReply *reply, gpointer data) {
  auto *w = static_cast<tureen_window *>(data);
  if (w->closing) return FALSE;
  auto *r = new tureen_reply{webkit_script_message_reply_ref(reply), JSC_VALUE(g_object_ref(v)), w};
  w->replies.insert(r);
  GBytes *bytes = jsc_value_is_string(v) ? jsc_value_to_string_as_bytes(v) : nullptr;
  gsize len = 0;
  const void *p = bytes ? g_bytes_get_data(bytes, &len) : nullptr;
  // WebKitGTK does not report the sending frame. The navigation policy keeps
  // every frame on the app origin, so the top-level origin is reported.
  std::string origin = origin_of(webkit_web_view_get_uri(w->view));
  g_cb.on_message(g_cb.ctx, w, origin.c_str(), static_cast<const uint8_t *>(p ? p : ""), p ? len : 0, r);
  if (bytes) g_bytes_unref(bytes);
  return TRUE;
}

gboolean on_decide_policy(WebKitWebView *, WebKitPolicyDecision *d, WebKitPolicyDecisionType type, gpointer data) {
  auto *w = static_cast<tureen_window *>(data);
  if (type == WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION) {
    webkit_policy_decision_ignore(d);  // no popups in Phase 2
    return TRUE;
  }
  if (type != WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION) return FALSE;
  WebKitNavigationAction *a =
      webkit_navigation_policy_decision_get_navigation_action(WEBKIT_NAVIGATION_POLICY_DECISION(d));
  const char *uri = webkit_uri_request_get_uri(webkit_navigation_action_get_request(a));
  if (g_cb.on_navigate(g_cb.ctx, w, uri ? uri : ""))
    webkit_policy_decision_use(d);
  else
    webkit_policy_decision_ignore(d);
  return TRUE;
}

void initial_load(tureen_window *w, bool ok) {
  auto callback = w->initial_load;
  w->initial_load = nullptr;
  if (callback && !w->closing) callback(ok);
}

gboolean on_load_failed(WebKitWebView *, WebKitLoadEvent, const char *, GError *, gpointer data) {
  initial_load(static_cast<tureen_window *>(data), false);
  return FALSE;
}

void on_load_changed(WebKitWebView *view, WebKitLoadEvent ev, gpointer data) {
  auto *w = static_cast<tureen_window *>(data);
  if (ev == WEBKIT_LOAD_COMMITTED && !w->closing) g_cb.on_document(g_cb.ctx, w);
  if (ev == WEBKIT_LOAD_FINISHED) tureen_gtk_page_loaded();
  if (ev == WEBKIT_LOAD_FINISHED && w->initial_load) {
    auto *resource = webkit_web_view_get_main_resource(view);
    auto *response = resource ? webkit_web_resource_get_response(resource) : nullptr;
    const auto status = response ? webkit_uri_response_get_status_code(response) : 0;
    initial_load(w, status >= 200 && status < 300 && origin_of(webkit_web_view_get_uri(view)) == "tureen://app");
  }
}

gboolean on_permission(WebKitWebView *, WebKitPermissionRequest *req, gpointer) {
  webkit_permission_request_deny(req);  // device permissions arrive with Phase 6 modules
  return TRUE;
}

void on_destroy(GtkWidget *, gpointer data) {
  auto *w = static_cast<tureen_window *>(data);
  w->closing = true;
  // The view may outlive this struct briefly: detach every handler first.
  g_object_set_data(G_OBJECT(w->view), "tureen-window", nullptr);
  g_signal_handlers_disconnect_by_data(w->view, w);
  g_signal_handlers_disconnect_by_data(webkit_web_view_get_user_content_manager(w->view), w);
  tureen_gtk_window_destroyed(w);  // fails pending dialogs and menus
  g_cb.on_close(g_cb.ctx, w);
  for (auto *r : w->replies) drop_reply(r);
  for (auto *r : w->requests) drop_request(r);
  w->replies.clear();
  w->requests.clear();
  g_windows.erase(w);
  delete w;
}

void on_scheme(WebKitURISchemeRequest *req, gpointer) {
  WebKitWebView *view = webkit_uri_scheme_request_get_web_view(req);
  auto *w = view ? static_cast<tureen_window *>(g_object_get_data(G_OBJECT(view), "tureen-window")) : nullptr;
  if (!w || w->closing) {
    GError *e = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "no window");
    webkit_uri_scheme_request_finish_error(req, e);
    g_error_free(e);
    return;
  }
  auto *r = new tureen_scheme_request{};
  r->req = WEBKIT_URI_SCHEME_REQUEST(g_object_ref(req));
  r->w = w;
  const char *uri = webkit_uri_scheme_request_get_uri(req);
  const char *method = webkit_uri_scheme_request_get_http_method(req);
  r->url = uri ? uri : "";
  r->method = method ? method : "GET";
  w->requests.insert(r);
  g_cb.on_scheme(g_cb.ctx, w, r);
}

struct TimerData {
  uint64_t id;
  tureen_main_fn fn;
  void *arg;
};

gboolean timer_fire(gpointer p) {
  auto *t = static_cast<TimerData *>(p);
  g_timers.erase(t->id);
  t->fn(t->arg);
  return G_SOURCE_REMOVE;
}

struct PostData {
  tureen_main_fn fn;
  void *arg;
};

gboolean post_fire(gpointer p) {
  auto *d = static_cast<PostData *>(p);
  d->fn(d->arg);
  delete d;
  return G_SOURCE_REMOVE;
}

bool known(tureen_window *w) { return w && g_windows.count(w) && !w->closing; }

}  // namespace

bool tureen_gtk_known(tureen_window *w) { return known(w); }

extern "C" {

tureen_status tureen_pal_init(const tureen_pal_callbacks *cb) {
  if (!cb || !cb->on_message || !cb->on_scheme || !cb->on_navigate || !cb->on_close || !cb->on_document)
    return TUREEN_INVALID_ARGUMENT;
  if (g_inited) return TUREEN_ERROR;
  if (!gtk_init_check(nullptr, nullptr)) return TUREEN_ERROR;
  g_cb = *cb;
  g_inited = true;
  return TUREEN_OK;
}

int tureen_pal_run(void) {
  if (!g_inited) return 1;
  g_running = true;
  if (!g_stopped) gtk_main();
  g_running = false;
  g_stopped = true;
  return g_exit_code;
}

void tureen_pal_quit(int code) {
  g_exit_code = code;
  g_stopped = true;
  if (g_running && gtk_main_level() > 0) gtk_main_quit();
}

tureen_status tureen_pal_post_main(tureen_main_fn fn, void *arg) {
  if (!fn) return TUREEN_INVALID_ARGUMENT;
  if (g_stopped) return TUREEN_ERROR;
  g_idle_add_full(G_PRIORITY_DEFAULT, post_fire, new PostData{fn, arg}, nullptr);
  return TUREEN_OK;
}

uint64_t tureen_pal_timer_start(uint32_t ms, tureen_main_fn fn, void *arg) {
  if (!fn) return 0;
  uint64_t id = g_next_timer++;
  auto *t = new TimerData{id, fn, arg};
  guint src = g_timeout_add_full(G_PRIORITY_DEFAULT, ms, timer_fire, t, [](gpointer p) {
    delete static_cast<TimerData *>(p);
  });
  g_timers[id] = src;
  return id;
}

void tureen_pal_timer_cancel(uint64_t timer) {
  auto it = g_timers.find(timer);
  if (it == g_timers.end()) return;
  g_source_remove(it->second);
  g_timers.erase(it);
}

int64_t tureen_pal_now_ns(void) {
  timespec t{};
  clock_gettime(CLOCK_MONOTONIC, &t);
  return static_cast<int64_t>(t.tv_sec) * 1000000000 + t.tv_nsec;
}

tureen_status tureen_pal_scheme_register(const char *scheme) {
  if (!g_inited || !scheme || !*scheme) return TUREEN_INVALID_ARGUMENT;
  if (!g_scheme.empty()) return TUREEN_ERROR;
  WebKitWebContext *ctx = webkit_web_context_get_default();
  webkit_web_context_register_uri_scheme(ctx, scheme, on_scheme, nullptr, nullptr);
  WebKitSecurityManager *sm = webkit_web_context_get_security_manager(ctx);
  webkit_security_manager_register_uri_scheme_as_secure(sm, scheme);
  webkit_security_manager_register_uri_scheme_as_cors_enabled(sm, scheme);
  g_scheme = scheme;
  return TUREEN_OK;
}

tureen_status tureen_pal_window_create(const tureen_window_desc *d, tureen_window **out) {
  if (!g_inited || !d || !out || !d->url) return TUREEN_INVALID_ARGUMENT;
  auto *w = new tureen_window{};
  WebKitUserContentManager *ucm = webkit_user_content_manager_new();
  g_signal_connect(ucm, "script-message-with-reply-received::tureen", G_CALLBACK(on_message), w);
  webkit_user_content_manager_register_script_message_handler_with_reply(ucm, "tureen", nullptr);
  if (d->init_js && d->init_js_len) {
    std::string src(d->init_js, d->init_js_len);
    WebKitUserScript *us = webkit_user_script_new(src.c_str(), WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
                                                  WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START, nullptr, nullptr);
    webkit_user_content_manager_add_script(ucm, us);
    webkit_user_script_unref(us);
  }
  w->view = WEBKIT_WEB_VIEW(webkit_web_view_new_with_user_content_manager(ucm));
  g_object_unref(ucm);
  WebKitSettings *s = webkit_web_view_get_settings(w->view);
  webkit_settings_set_enable_developer_extras(s, d->devtools ? TRUE : FALSE);
  if (!!webkit_settings_get_enable_developer_extras(s) != !!d->devtools) {
    std::fprintf(stderr, "tureen: cannot enforce WebView inspection setting\n");
    g_object_ref_sink(w->view);
    g_object_unref(w->view);
    delete w;
    return TUREEN_ERROR;
  }
  webkit_settings_set_javascript_can_open_windows_automatically(s, FALSE);
  tureen_gtk_configure_view(s);
  webkit_settings_set_enable_write_console_messages_to_stdout(s, g_getenv("TUREEN_CONSOLE") ? TRUE : FALSE);
  g_object_set_data(G_OBJECT(w->view), "tureen-window", w);
  g_signal_connect(w->view, "decide-policy", G_CALLBACK(on_decide_policy), w);
  g_signal_connect(w->view, "load-changed", G_CALLBACK(on_load_changed), w);
  if ((w->initial_load = d->initial_load))
    g_signal_connect(w->view, "load-failed", G_CALLBACK(on_load_failed), w);
  g_signal_connect(w->view, "permission-request", G_CALLBACK(on_permission), w);

  w->win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  gtk_window_set_title(GTK_WINDOW(w->win), d->title ? d->title : "Tureen");
  gtk_window_set_default_size(GTK_WINDOW(w->win), d->width > 0 ? d->width : 800, d->height > 0 ? d->height : 600);
  // A vertical box: the menu bar (menu module) above the WebView.
  w->box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_box_pack_end(GTK_BOX(w->box), GTK_WIDGET(w->view), TRUE, TRUE, 0);
  gtk_container_add(GTK_CONTAINER(w->win), w->box);
  g_signal_connect(w->view, "drag-data-received", G_CALLBACK(tureen_gtk_drag_data_received), w);
  g_signal_connect(w->win, "destroy", G_CALLBACK(on_destroy), w);
  g_windows.insert(w);
  // A hidden window realizes its children so that the page loads; showing
  // it later maps only the toplevel.
  if (d->hidden)
    gtk_widget_show_all(w->box);
  else
    gtk_widget_show_all(w->win);
  // Load from the main loop so the core registers the window first.
  struct Load {
    tureen_window *w;
    std::string url;
  };
  g_idle_add_full(
      G_PRIORITY_DEFAULT,
      [](gpointer p) -> gboolean {
        auto *l = static_cast<Load *>(p);
        if (known(l->w)) webkit_web_view_load_uri(l->w->view, l->url.c_str());
        return G_SOURCE_REMOVE;
      },
      new Load{w, d->url}, [](gpointer p) { delete static_cast<Load *>(p); });
  *out = w;
  return TUREEN_OK;
}

tureen_status tureen_pal_window_close(tureen_window *w) {
  if (!known(w)) return TUREEN_INVALID_ARGUMENT;
  gtk_widget_destroy(w->win);  // emits "destroy" -> on_close
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_title(tureen_window *w, const char *title) {
  if (!known(w) || !title) return TUREEN_INVALID_ARGUMENT;
  gtk_window_set_title(GTK_WINDOW(w->win), title);
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_size(tureen_window *w, int width, int height) {
  if (!known(w) || width <= 0 || height <= 0) return TUREEN_INVALID_ARGUMENT;
  gtk_window_resize(GTK_WINDOW(w->win), width, height);
  w->want_w = width;
  w->want_h = height;
  w->want_at = g_get_monotonic_time();
  return TUREEN_OK;
}

tureen_status tureen_pal_window_get_size(tureen_window *w, int *width, int *height) {
  if (!known(w) || !width || !height) return TUREEN_INVALID_ARGUMENT;
  gtk_window_get_size(GTK_WINDOW(w->win), width, height);
  if (w->want_w > 0) {
    // Until the window manager applies the resize (or 1 s passes), report
    // the requested size instead of the previous one.
    if ((*width == w->want_w && *height == w->want_h) ||
        g_get_monotonic_time() - w->want_at > G_USEC_PER_SEC) {
      w->want_w = w->want_h = 0;
    } else {
      *width = w->want_w;
      *height = w->want_h;
    }
  }
  return TUREEN_OK;
}

tureen_status tureen_pal_window_focus(tureen_window *w) {
  if (!known(w)) return TUREEN_INVALID_ARGUMENT;
  gtk_window_present(GTK_WINDOW(w->win));
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_visible(tureen_window *w, int visible) {
  if (!known(w)) return TUREEN_INVALID_ARGUMENT;
  if (visible)
    gtk_widget_show(w->win);
  else
    gtk_widget_hide(w->win);
  return TUREEN_OK;
}

namespace {
struct Snapshot {
  tureen_snapshot_done done;
  void *ctx;
};

cairo_status_t append_png(void *closure, const unsigned char *data, unsigned int len) {
  static_cast<std::string *>(closure)->append(reinterpret_cast<const char *>(data), len);
  return CAIRO_STATUS_SUCCESS;
}

void on_snapshot(GObject *view, GAsyncResult *res, gpointer data) {
  std::unique_ptr<Snapshot> s(static_cast<Snapshot *>(data));
  GError *err = nullptr;
  cairo_surface_t *surface = webkit_web_view_get_snapshot_finish(WEBKIT_WEB_VIEW(view), res, &err);
  if (err) g_error_free(err);
  std::string png;
  bool ok = surface && cairo_surface_write_to_png_stream(surface, append_png, &png) == CAIRO_STATUS_SUCCESS;
  if (surface) cairo_surface_destroy(surface);
  if (ok)
    s->done(s->ctx, TUREEN_OK, reinterpret_cast<const uint8_t *>(png.data()), png.size());
  else
    s->done(s->ctx, TUREEN_ERROR, nullptr, 0);
}
}  // namespace

const char *tureen_pal_webview_version(void) {
  static char buf[64];
  std::snprintf(buf, sizeof buf, "WebKitGTK %u.%u.%u", webkit_get_major_version(), webkit_get_minor_version(),
                webkit_get_micro_version());
  return buf;
}

tureen_status tureen_pal_window_snapshot(tureen_window *w, tureen_snapshot_done done, void *ctx) {
  if (!known(w) || !done) return TUREEN_INVALID_ARGUMENT;
  // WebKit keeps the view alive until the callback, which runs on the main
  // loop even if the window is destroyed first (it then reports an error).
  webkit_web_view_get_snapshot(w->view, WEBKIT_SNAPSHOT_REGION_VISIBLE, WEBKIT_SNAPSHOT_OPTIONS_NONE, nullptr,
                               on_snapshot, new Snapshot{done, ctx});
  return TUREEN_OK;
}

tureen_status tureen_pal_webview_eval(tureen_window *w, const char *js, size_t len) {
  if (!known(w) || !js) return TUREEN_INVALID_ARGUMENT;
  webkit_web_view_evaluate_javascript(w->view, js, static_cast<gssize>(len), nullptr, nullptr, nullptr, nullptr,
                                      nullptr);
  return TUREEN_OK;
}

tureen_status tureen_pal_webview_post(tureen_window *w, const uint8_t *json, size_t len) {
  if (!known(w) || !json) return TUREEN_INVALID_ARGUMENT;
  std::string js = "window.__tureen_recv&&window.__tureen_recv(";
  js.append(reinterpret_cast<const char *>(json), len);
  js += ");";
  return tureen_pal_webview_eval(w, js.data(), js.size());
}

tureen_status tureen_pal_reply(tureen_reply *r, const uint8_t *json, size_t len) {
  if (!r) return TUREEN_INVALID_ARGUMENT;
  tureen_window *w = r->w;
  if (!w->replies.erase(r)) return TUREEN_INVALID_ARGUMENT;
  GBytes *b = g_bytes_new(json, len);
  JSCValue *v = jsc_value_new_string_from_bytes(jsc_value_get_context(r->msg), b);
  g_bytes_unref(b);
  webkit_script_message_reply_return_value(r->reply, v);
  g_object_unref(v);
  drop_reply(r);
  return TUREEN_OK;
}

const char *tureen_pal_scheme_url(tureen_scheme_request *r) { return r ? r->url.c_str() : nullptr; }
const char *tureen_pal_scheme_method(tureen_scheme_request *r) { return r ? r->method.c_str() : nullptr; }

tureen_status tureen_pal_scheme_body(tureen_scheme_request *r, const uint8_t **data, size_t *len) {
  if (!r || !data || !len) return TUREEN_INVALID_ARGUMENT;
  if (!r->body_read) {
    r->body_read = true;
    GInputStream *in = webkit_uri_scheme_request_get_http_body(r->req);
    GByteArray *buf = g_byte_array_new();
    if (in) {
      guint8 chunk[65536];
      gssize n;
      while ((n = g_input_stream_read(in, chunk, sizeof chunk, nullptr, nullptr)) > 0) {
        g_byte_array_append(buf, chunk, static_cast<guint>(n));
        if (buf->len > kMaxBody) break;
      }
      if (n < 0) r->body_ok = false;
      g_object_unref(in);
    }
    r->body = g_byte_array_free_to_bytes(buf);
  }
  if (!r->body_ok) return TUREEN_ERROR;
  gsize n = 0;
  *data = static_cast<const uint8_t *>(g_bytes_get_data(r->body, &n));
  *len = n;
  return TUREEN_OK;
}

tureen_status tureen_pal_scheme_finish(tureen_scheme_request *r, int status, const char *mime, const char *headers,
                                       const uint8_t *data, size_t len) {
  if (!r) return TUREEN_INVALID_ARGUMENT;
  if (!r->w->requests.erase(r)) return TUREEN_INVALID_ARGUMENT;
  GBytes *b = g_bytes_new(data, len);
  GInputStream *in = g_memory_input_stream_new_from_bytes(b);
  g_bytes_unref(b);
  WebKitURISchemeResponse *resp = webkit_uri_scheme_response_new(in, static_cast<gint64>(len));
  g_object_unref(in);
  webkit_uri_scheme_response_set_status(resp, static_cast<guint>(status), nullptr);
  webkit_uri_scheme_response_set_content_type(resp, mime ? mime : "application/octet-stream");
  SoupMessageHeaders *h = soup_message_headers_new(SOUP_MESSAGE_HEADERS_RESPONSE);
  // set_http_headers replaces every header, Content-Type included.
  soup_message_headers_append(h, "Content-Type", mime ? mime : "application/octet-stream");
  soup_message_headers_append(h, "Cross-Origin-Resource-Policy", "same-origin");
  soup_message_headers_append(h, "Cache-Control", "no-store");
  if (headers) {
    std::string all(headers);
    size_t pos = 0;
    while (pos < all.size()) {
      size_t nl = all.find('\n', pos);
      if (nl == std::string::npos) nl = all.size();
      std::string line = all.substr(pos, nl - pos);
      size_t colon = line.find(": ");
      if (colon != std::string::npos)
        soup_message_headers_append(h, line.substr(0, colon).c_str(), line.substr(colon + 2).c_str());
      pos = nl + 1;
    }
  }
  webkit_uri_scheme_response_set_http_headers(resp, h);  // takes ownership
  webkit_uri_scheme_request_finish_with_response(r->req, resp);
  g_object_unref(resp);
  drop_request(r);
  return TUREEN_OK;
}

tureen_status tureen_pal_scheme_fail(tureen_scheme_request *r, int status, const char *reason) {
  const char *text = reason ? reason : "";
  return tureen_pal_scheme_finish(r, status, "text/plain", nullptr, reinterpret_cast<const uint8_t *>(text),
                                  std::strlen(text));
}

}  // extern "C"
