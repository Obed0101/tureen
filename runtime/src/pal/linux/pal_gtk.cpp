// Linux PAL: GTK 3 + WebKitGTK (webkit2gtk-4.1, 2.40 or newer).
//  - message channel: script message handler with reply ("tureen")
//  - byte channel:    custom URI scheme with request bodies
//  - events:          webkit_web_view_evaluate_javascript
// No listening socket is opened (specs/core/IPC.md).
#include <gtk/gtk.h>
#include <libsoup/soup.h>
#include <webkit2/webkit2.h>

#include <algorithm>
#include <array>
#include <string_view>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <string>
#include <unordered_map>

#include "../../safety/opaque_ops.h"
#include "../../safety/byte_view.h"
#include "async_ops.h"
#include "pal_gtk_internal.h"
#include "tureen/pal.h"
#include "../post_main.h"
#include "window_registry.h"

using WindowId = tureen::safety::Handle<tureen_window>;

// Owned by their window (replies, requests) until answered or the window
// closes. They name the window by handle, not by pointer.
struct tureen_reply {
  WebKitScriptMessageReply *reply;
  JSCValue *msg;  // keeps the JS context alive for the reply value
  WindowId window;
  ~tureen_reply() {
    webkit_script_message_reply_unref(reply);
    g_object_unref(msg);
  }
};

struct tureen_scheme_request {
  WebKitURISchemeRequest *req;
  WindowId window;
  std::string url, method;
  GBytes *body = nullptr;
  bool body_read = false;
  bool body_ok = true;
  ~tureen_scheme_request() {
    if (body) g_bytes_unref(body);
    if (req) g_object_unref(req);
  }
};

namespace {

tureen::safety::OpaqueOps<tureen_reply> g_replies;
tureen::safety::OpaqueOps<tureen_scheme_request> g_requests;
tureen_pal_callbacks g_cb{};
bool g_inited = false;
std::atomic<bool> g_running{false};
std::atomic<bool> g_stopped{false};
int g_exit_code = 0;
std::string g_scheme;
// Owns every window. Main thread only.
tureen::gtk::WindowRegistry<tureen_window> g_windows;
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

// The live window behind a callback's user_data, or nullptr.
tureen_window *window_from(gpointer ctx) { return g_windows.from_context(ctx); }

gboolean on_message(WebKitUserContentManager *, JSCValue *v, WebKitScriptMessageReply *reply, gpointer ctx) {
  tureen_window *w = window_from(ctx);
  if (!w || w->closing) return FALSE;
  auto op = std::make_unique<tureen_reply>();
  op->reply = webkit_script_message_reply_ref(reply);
  op->msg = JSC_VALUE(g_object_ref(v));
  op->window = w->self;
  auto *r = g_replies.start(std::move(op));
  if (!r) return FALSE;
  w->replies.insert(r);
  GBytes *bytes = jsc_value_is_string(v) ? jsc_value_to_string_as_bytes(v) : nullptr;
  gsize len = 0;
  const void *p = bytes ? g_bytes_get_data(bytes, &len) : nullptr;
  // WebKitGTK does not report the sending frame. The navigation policy keeps
  // every frame on the app origin, so the top-level origin is reported.
  std::string origin = origin_of(webkit_web_view_get_uri(w->view.get()));
  g_cb.on_message(g_cb.ctx, w, origin.c_str(), static_cast<const uint8_t *>(p ? p : ""), p ? len : 0, r);
  if (bytes) g_bytes_unref(bytes);
  return TRUE;
}

gboolean on_decide_policy(WebKitWebView *, WebKitPolicyDecision *d, WebKitPolicyDecisionType type, gpointer ctx) {
  tureen_window *w = window_from(ctx);
  if (!w || type == WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION) {
    // No popups in Phase 2, and no navigation once the window is gone.
    webkit_policy_decision_ignore(d);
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

gboolean on_load_failed(WebKitWebView *, WebKitLoadEvent, const char *, GError *, gpointer ctx) {
  if (tureen_window *w = window_from(ctx)) initial_load(w, false);
  return FALSE;
}

void on_load_changed(WebKitWebView *view, WebKitLoadEvent ev, gpointer ctx) {
  tureen_window *w = window_from(ctx);
  if (ev == WEBKIT_LOAD_COMMITTED && w && !w->closing) g_cb.on_document(g_cb.ctx, w);
  if (ev == WEBKIT_LOAD_FINISHED) tureen_gtk_page_loaded();
  if (ev == WEBKIT_LOAD_FINISHED && w && w->initial_load) {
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

gboolean on_delete_event(GtkWidget *, GdkEvent *, gpointer data) {
  auto *w = window_from(data);
  if (!w || w->closing) return FALSE;
  // Returning TRUE stops GTK from destroying the window. gtk_widget_destroy,
  // the runtime-decided close, does not emit this event.
  if (!g_cb.on_close_request) return FALSE;
  return g_cb.on_close_request(g_cb.ctx, w) ? FALSE : TRUE;
}

void on_destroy(GtkWidget *, gpointer ctx) {
  tureen_window *w = window_from(ctx);
  if (!w || w->closing) return;
  w->closing = true;
  // The view may outlive this struct: detach every handler first. Handlers
  // that still run later find a stale handle and do nothing.
  WebKitWebView *view = w->view.get();
  g_object_set_data(G_OBJECT(view), "tureen-window", nullptr);
  g_signal_handlers_disconnect_by_data(view, ctx);
  g_signal_handlers_disconnect_by_data(webkit_web_view_get_user_content_manager(view), ctx);
  tureen_gtk_window_destroyed(w);  // fails pending dialogs and menus
  g_cb.on_close(g_cb.ctx, w);
  for (auto *r : w->replies) g_replies.take(r);
  for (auto *r : w->requests) g_requests.take(r);
  w->replies.clear();
  w->requests.clear();
  // Drops the view reference; the box still holds the widget until GTK
  // destroys the children of the toplevel.
  g_windows.destroy(w->self);
}

void on_scheme(WebKitURISchemeRequest *req, gpointer) {
  WebKitWebView *view = webkit_uri_scheme_request_get_web_view(req);
  // The view carries its window's handle, not a pointer.
  tureen_window *w = view ? window_from(g_object_get_data(G_OBJECT(view), "tureen-window")) : nullptr;
  if (!w || w->closing) {
    GError *e = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "no window");
    webkit_uri_scheme_request_finish_error(req, e);
    g_error_free(e);
    return;
  }
  auto r = std::make_unique<tureen_scheme_request>();
  r->req = WEBKIT_URI_SCHEME_REQUEST(g_object_ref(req));
  r->window = w->self;
  const char *uri = webkit_uri_scheme_request_get_uri(req);
  const char *method = webkit_uri_scheme_request_get_http_method(req);
  r->url = uri ? uri : "";
  r->method = method ? method : "GET";
  auto *token = g_requests.start(std::move(r));
  if (!token) {
    GError *error = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_FAILED, "too many requests");
    webkit_uri_scheme_request_finish_error(req, error);
    g_error_free(error);
    return;
  }
  w->requests.insert(token);
  g_cb.on_scheme(g_cb.ctx, w, token);
}

tureen::gtk::SourceCalls g_sources;

void source_destroy(gpointer p) { g_sources.take(p); }

gboolean post_fire(gpointer p) {
  if (auto call = g_sources.take(p)) (*call)();
  return G_SOURCE_REMOVE;
}

// For pointers from the C ABI: looks w up without dereferencing it first.
bool known(tureen_window *w) {
  tureen_window *live = g_windows.find(w);
  return live && !live->closing;
}

bool g_theme_captured = false;
gboolean g_initial_prefer_dark = FALSE;

void apply_theme(int theme) {
  // Approximation: GTK has no per-window appearance. The global preference
  // also switches prefers-color-scheme for WebKitGTK and affects every window.
  GtkSettings *settings = gtk_settings_get_default();
  if (!settings) return;
  if (!g_theme_captured) {
    g_object_get(settings, "gtk-application-prefer-dark-theme", &g_initial_prefer_dark, nullptr);
    g_theme_captured = true;
  }
  gboolean prefer_dark = theme == TUREEN_THEME_DARK    ? TRUE
                          : theme == TUREEN_THEME_LIGHT ? FALSE
                                                        : g_initial_prefer_dark;
  g_object_set(settings, "gtk-application-prefer-dark-theme", prefer_dark, nullptr);
}

// Geometry getters also work while the window closes: the core saves the
// final state from on_destroy, before the struct is deleted.
bool present(tureen_window *w) { return g_windows.find(w) && w->win; }

// GTK CSS wants rgba(r,g,b,a); the PAL boundary uses "#RRGGBB" or
// "#RRGGBBAA". Returns an empty string for an invalid value.
std::string css_color(const char *text) {
  if (!text || *text != '#') return {};
  const std::string_view color(text);
  size_t n = color.size();
  if (n != 7 && n != 9) return {};
  std::array<int, 4> v{0, 0, 0, 255};
  for (size_t i = 1; i < n; i += 2) {
    int x = 0;
    for (size_t j = 0; j < 2; j++) {
      char c = color[i + j];
      int d = c >= '0' && c <= '9' ? c - '0'
              : c >= 'a' && c <= 'f' ? c - 'a' + 10
              : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                     : -1;
      if (d < 0) return {};
      x = x * 16 + d;
    }
    v.at((i - 1) / 2) = x;
  }
  return "rgba(" + std::to_string(v[0]) + "," + std::to_string(v[1]) + "," + std::to_string(v[2]) + "," +
         std::to_string(v[3] / 255.0) + ")";
}

// The work area of the monitor with the largest overlap with the rectangle,
// or the nearest monitor when it lies wholly off-screen.
bool monitor_work_area(int x, int y, int width, int height, int *ax, int *ay, int *aw, int *ah) {
  GdkDisplay *display = gdk_display_get_default();
  if (!display) return false;
  GdkRectangle want{x, y, width, height};
  int count = gdk_display_get_n_monitors(display);
  GdkMonitor *best = nullptr;
  double best_score = -1e18;
  for (int i = 0; i < count; i++) {
    GdkMonitor *monitor = gdk_display_get_monitor(display, i);
    if (!monitor) continue;
    GdkRectangle area{};
    gdk_monitor_get_workarea(monitor, &area);
    GdkRectangle inter{};
    bool overlaps = gdk_rectangle_intersect(&area, &want, &inter) != FALSE;
    double dx = (area.x + area.width / 2.0) - (want.x + want.width / 2.0);
    double dy = (area.y + area.height / 2.0) - (want.y + want.height / 2.0);
    double score = overlaps ? static_cast<double>(inter.width) * inter.height : -std::sqrt(dx * dx + dy * dy);
    if (!best || score > best_score) {
      best = monitor;
      best_score = score;
    }
  }
  if (!best) return false;
  GdkRectangle area{};
  gdk_monitor_get_workarea(best, &area);
  *ax = area.x;
  *ay = area.y;
  *aw = area.width;
  *ah = area.height;
  return true;
}

// Keeps a requested position inside the visible screen. GTK cannot force the
// window manager to keep a window on screen during a user drag, so this is a
// placement-time approximation (documented in the configuration guide).
void clamp_position(int *x, int *y, int width, int height) {
  int ax = 0, ay = 0, aw = 0, ah = 0;
  if (!monitor_work_area(*x, *y, width, height, &ax, &ay, &aw, &ah)) return;
  if (*x < ax) *x = ax;
  if (*x > ax + aw - width) *x = std::max(ax, ax + aw - width);
  if (*y < ay) *y = ay;
  if (*y > ay + ah - height) *y = std::max(ay, ay + ah - height);
}

gboolean on_configure(GtkWidget *widget, GdkEventConfigure *c, gpointer data) {
  auto *w = window_from(data);
  if (w && c) {
    w->last_x = c->x;
    w->last_y = c->y;
    w->last_w = c->width;
    w->last_h = c->height;
    if (!w->closing && g_cb.on_window_geometry) g_cb.on_window_geometry(g_cb.ctx, w);
  }
  return FALSE;  // let GTK handle the event
}

}  // namespace

bool tureen_gtk_known(tureen_window *w) { return known(w); }

int tureen_gtk_request_quit(void) {
  if (!g_cb.on_quit_request) {
    tureen_pal_quit(0);
    return 1;
  }
  return g_cb.on_quit_request(g_cb.ctx);
}

tureen_window *tureen_gtk_window_from_context(gpointer ctx) { return window_from(ctx); }

bool tureen::pal::post_owned(std::function<void()> call) {
  if (g_stopped || !call) return false;
  auto *token = g_sources.add(std::move(call));
  if (!token) return false;
  if (g_idle_add_full(G_PRIORITY_DEFAULT, post_fire, token, source_destroy)) return true;
  source_destroy(token);
  return false;
}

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
  return tureen::pal::post_owned([fn, arg] { fn(arg); }) ? TUREEN_OK : TUREEN_ERROR;
}

uint64_t tureen_pal_timer_start(uint32_t ms, tureen_main_fn fn, void *arg) {
  if (!fn) return 0;
  uint64_t id = g_next_timer++;
  auto *token = g_sources.add([id, fn, arg] {
    g_timers.erase(id);
    fn(arg);
  });
  if (!token) return 0;
  guint src = g_timeout_add_full(G_PRIORITY_DEFAULT, ms, post_fire, token, source_destroy);
  if (!src) {
    source_destroy(token);
    return 0;
  }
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
  // Custom chrome is part of the macOS title bar; GTK cannot draw the page
  // under a transparent title bar or hide the title text. Report it instead
  // of ignoring the request.
  if (d->title_bar_style != TUREEN_TITLE_BAR_VISIBLE || d->hidden_title) return TUREEN_UNSUPPORTED;
  std::string background = d->background_color ? css_color(d->background_color) : std::string();
  if (d->background_color && background.empty()) return TUREEN_INVALID_ARGUMENT;
  const WindowId id = g_windows.adopt(std::make_unique<tureen_window>());
  tureen_window *w = g_windows.get(id);
  if (!w) return TUREEN_ERROR;
  w->self = id;
  // Every callback below gets the handle as user_data, never the pointer.
  gpointer ctx = id.to_context();
  WebKitUserContentManager *ucm = webkit_user_content_manager_new();
  g_signal_connect(ucm, "script-message-with-reply-received::tureen", G_CALLBACK(on_message), ctx);
  webkit_user_content_manager_register_script_message_handler_with_reply(ucm, "tureen", nullptr);
  if (d->init_js && d->init_js_len) {
    std::string src(d->init_js, d->init_js_len);
    WebKitUserScript *us = webkit_user_script_new(src.c_str(), WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
                                                  WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START, nullptr, nullptr);
    webkit_user_content_manager_add_script(ucm, us);
    webkit_user_script_unref(us);
  }
  // Sink the floating reference: the window owns one reference to the view.
  w->view.reset(WEBKIT_WEB_VIEW(g_object_ref_sink(webkit_web_view_new_with_user_content_manager(ucm))));
  g_object_unref(ucm);
  WebKitWebView *view = w->view.get();
  WebKitSettings *s = webkit_web_view_get_settings(view);
  webkit_settings_set_enable_developer_extras(s, d->devtools ? TRUE : FALSE);
  if (!!webkit_settings_get_enable_developer_extras(s) != !!d->devtools) {
    std::fprintf(stderr, "tureen: cannot enforce WebView inspection setting\n");
    g_windows.destroy(id);  // releases the only reference to the view
    return TUREEN_ERROR;
  }
  webkit_settings_set_javascript_can_open_windows_automatically(s, FALSE);
  tureen_gtk_configure_view(s);
  webkit_settings_set_enable_write_console_messages_to_stdout(s, g_getenv("TUREEN_CONSOLE") ? TRUE : FALSE);
  g_object_set_data(G_OBJECT(view), "tureen-window", ctx);
  g_signal_connect(view, "decide-policy", G_CALLBACK(on_decide_policy), ctx);
  g_signal_connect(view, "load-changed", G_CALLBACK(on_load_changed), ctx);
  w->initial_load = d->initial_load;
  if (w->initial_load)
    g_signal_connect(view, "load-failed", G_CALLBACK(on_load_failed), ctx);
  g_signal_connect(view, "permission-request", G_CALLBACK(on_permission), ctx);

  w->win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  gtk_window_set_title(GTK_WINDOW(w->win), d->title ? d->title : "Tureen");
  int width = d->width > 0 ? d->width : 800;
  int height = d->height > 0 ? d->height : 600;
  gtk_window_set_default_size(GTK_WINDOW(w->win), width, height);
  w->last_w = width;
  w->last_h = height;
  w->prevent_overflow = d->prevent_overflow != 0;
  if (d->min_width > 0 || d->min_height > 0) {
    GdkGeometry hints{};
    hints.min_width = d->min_width;
    hints.min_height = d->min_height;
    gtk_window_set_geometry_hints(GTK_WINDOW(w->win), nullptr, &hints, GDK_HINT_MIN_SIZE);
  }
  if (!background.empty()) {
    // The window background shows around the page; the WebView background
    // covers the page itself before the document paints.
    gtk_widget_set_name(w->win, "tureen-window");
    std::string css = "#tureen-window { background-color: " + background + "; }";
    GtkCssProvider *provider = gtk_css_provider_new();
    gtk_css_provider_load_from_data(provider, css.c_str(), -1, nullptr);
    gtk_style_context_add_provider(gtk_widget_get_style_context(w->win), GTK_STYLE_PROVIDER(provider),
                                   GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);
    GdkRGBA rgba{};
    if (gdk_rgba_parse(&rgba, background.c_str())) webkit_web_view_set_background_color(view, &rgba);
  }
  apply_theme(d->theme);
  if (d->has_position) {
    int x = d->x, y = d->y;
    if (w->prevent_overflow) clamp_position(&x, &y, width, height);
    gtk_window_move(GTK_WINDOW(w->win), x, y);
  } else if (d->center) {
    int ax = 0, ay = 0, aw = 0, ah = 0;
    if (monitor_work_area(0, 0, width, height, &ax, &ay, &aw, &ah))
      gtk_window_move(GTK_WINDOW(w->win), ax + (aw - width) / 2, ay + (ah - height) / 2);
  }
  if (d->maximized) gtk_window_maximize(GTK_WINDOW(w->win));
  // A vertical box: the menu bar (menu module) above the WebView.
  w->box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_box_pack_end(GTK_BOX(w->box), GTK_WIDGET(view), TRUE, TRUE, 0);
  gtk_container_add(GTK_CONTAINER(w->win), w->box);
  g_signal_connect(view, "drag-data-received", G_CALLBACK(tureen_gtk_drag_data_received), ctx);
  g_signal_connect(view, "drag-motion", G_CALLBACK(tureen_gtk_drag_motion), ctx);
  g_signal_connect(view, "drag-leave", G_CALLBACK(tureen_gtk_drag_leave), ctx);
  g_signal_connect(w->win, "delete-event", G_CALLBACK(on_delete_event), ctx);
  g_signal_connect(w->win, "destroy", G_CALLBACK(on_destroy), ctx);
  g_signal_connect(w->win, "configure-event", G_CALLBACK(on_configure), ctx);
  // A hidden window realizes its children so that the page loads; showing
  // it later maps only the toplevel.
  if (d->hidden)
    gtk_widget_show_all(w->box);
  else
    gtk_widget_show_all(w->win);
  // Load from the main loop so the core registers the window first.
  auto *load = g_sources.add([id, url = std::string(d->url)] {
    auto *lw = g_windows.get(id);
    if (lw && !lw->closing) webkit_web_view_load_uri(lw->view.get(), url.c_str());
  });
  if (!load || !g_idle_add_full(G_PRIORITY_DEFAULT, post_fire, load, source_destroy)) {
    source_destroy(load);
    gtk_widget_destroy(w->win);
    return TUREEN_ERROR;
  }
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

tureen_status tureen_pal_window_set_theme(tureen_window *w, int theme) {
  if (!known(w)) return TUREEN_INVALID_ARGUMENT;
  if (theme != TUREEN_THEME_SYSTEM && theme != TUREEN_THEME_LIGHT && theme != TUREEN_THEME_DARK)
    return TUREEN_INVALID_ARGUMENT;
  apply_theme(theme);
  return TUREEN_OK;
}

tureen_status tureen_pal_window_get_size(tureen_window *w, int *width, int *height) {
  if (!present(w) || !width || !height) return TUREEN_INVALID_ARGUMENT;
  if (w->closing || !gtk_widget_get_window(w->win)) {
    *width = w->last_w;
    *height = w->last_h;
    return TUREEN_OK;
  }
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

tureen_status tureen_pal_window_get_position(tureen_window *w, int *x, int *y) {
  if (!present(w) || !x || !y) return TUREEN_INVALID_ARGUMENT;
  if (w->closing || !gtk_widget_get_window(w->win)) {
    *x = w->last_x;
    *y = w->last_y;
    return TUREEN_OK;
  }
  gtk_window_get_position(GTK_WINDOW(w->win), x, y);
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_position(tureen_window *w, int x, int y) {
  if (!known(w)) return TUREEN_INVALID_ARGUMENT;
  int width = 0, height = 0;
  gtk_window_get_size(GTK_WINDOW(w->win), &width, &height);
  if (w->prevent_overflow) clamp_position(&x, &y, width, height);
  gtk_window_move(GTK_WINDOW(w->win), x, y);
  return TUREEN_OK;
}

tureen_status tureen_pal_window_start_drag(tureen_window *w) {
  if (!known(w)) return TUREEN_INVALID_ARGUMENT;
  GdkWindow *window = gtk_widget_get_window(w->win);
  if (!window) return TUREEN_UNSUPPORTED;
  GdkDisplay *display = gdk_window_get_display(window);
  GdkSeat *seat = display ? gdk_display_get_default_seat(display) : nullptr;
  GdkDevice *pointer = seat ? gdk_seat_get_pointer(seat) : nullptr;
  if (!pointer) return TUREEN_UNSUPPORTED;
  // The page message arrives outside a GDK event, so gtk_get_current_event()
  // is normally NULL and gtk_get_current_event_time() returns 0. Poll the
  // held button instead; a 0 timestamp works on X11 and may be ignored by
  // Wayland compositors.
  GdkModifierType mask = static_cast<GdkModifierType>(0);
  gint window_x = 0, window_y = 0;
  gdk_window_get_device_position(window, pointer, &window_x, &window_y, &mask);
  if (!(mask & GDK_BUTTON1_MASK)) return TUREEN_UNSUPPORTED;
  gint root_x = 0, root_y = 0;
  gdk_device_get_position(pointer, nullptr, &root_x, &root_y);
  gtk_window_begin_move_drag(GTK_WINDOW(w->win), 1, root_x, root_y, gtk_get_current_event_time());
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_maximized(tureen_window *w, int maximized) {
  if (!known(w)) return TUREEN_INVALID_ARGUMENT;
  if (maximized)
    gtk_window_maximize(GTK_WINDOW(w->win));
  else
    gtk_window_unmaximize(GTK_WINDOW(w->win));
  return TUREEN_OK;
}

tureen_status tureen_pal_window_get_maximized(tureen_window *w, int *maximized) {
  if (!present(w) || !maximized) return TUREEN_INVALID_ARGUMENT;
  *maximized = gtk_window_is_maximized(GTK_WINDOW(w->win)) ? 1 : 0;
  return TUREEN_OK;
}

tureen_status tureen_pal_window_get_fullscreen(tureen_window *w, int *fullscreen) {
  if (!present(w) || !fullscreen) return TUREEN_INVALID_ARGUMENT;
  GdkWindow *gw = gtk_widget_get_window(w->win);
  if (!gw) return TUREEN_UNSUPPORTED;
  *fullscreen = (gdk_window_get_state(gw) & GDK_WINDOW_STATE_FULLSCREEN) != 0 ? 1 : 0;
  return TUREEN_OK;
}

tureen_status tureen_pal_window_get_decorations(tureen_window *w, int *decorations) {
  if (!present(w) || !decorations) return TUREEN_INVALID_ARGUMENT;
  *decorations = gtk_window_get_decorated(GTK_WINDOW(w->win)) ? 1 : 0;
  return TUREEN_OK;
}

tureen_status tureen_pal_screen_work_area(int x, int y, int width, int height, int *area_x, int *area_y,
                                          int *area_width, int *area_height) {
  if (!area_x || !area_y || !area_width || !area_height) return TUREEN_INVALID_ARGUMENT;
  if (!monitor_work_area(x, y, width, height, area_x, area_y, area_width, area_height))
    return TUREEN_UNSUPPORTED;
  return TUREEN_OK;
}

namespace {
struct Snapshot {
  WindowId window;
  tureen_snapshot_done done;
  void *ctx;
  std::string png;
};
tureen::gtk::AsyncOps<Snapshot> g_snapshots;

cairo_status_t append_png(void *closure, const unsigned char *data, unsigned int len) {
  auto *snapshot = g_snapshots.from_context(closure);
  if (!snapshot) return CAIRO_STATUS_WRITE_ERROR;
  snapshot->png.append(tureen::safety::pal_bytes(data, len));
  return CAIRO_STATUS_SUCCESS;
}

void on_snapshot(GObject *view, GAsyncResult *res, gpointer data) {
  GError *err = nullptr;
  cairo_surface_t *surface = webkit_web_view_get_snapshot_finish(WEBKIT_WEB_VIEW(view), res, &err);
  if (err) g_error_free(err);
  bool ok = surface && cairo_surface_write_to_png_stream(surface, append_png, data) == CAIRO_STATUS_SUCCESS;
  if (surface) cairo_surface_destroy(surface);
  auto s = g_snapshots.take(decltype(g_snapshots)::Id::from_context(data));
  if (!s) return;
  auto *window = g_windows.get(s->window);
  if (ok && window && !window->closing)
    s->done(s->ctx, TUREEN_OK, tureen::safety::pal_data(s->png), s->png.size());
  else
    s->done(s->ctx, TUREEN_ERROR, nullptr, 0);
}
}  // namespace

const char *tureen_pal_webview_version(void) {
  static const std::string version = "WebKitGTK " + std::to_string(webkit_get_major_version()) + "." +
                                     std::to_string(webkit_get_minor_version()) + "." +
                                     std::to_string(webkit_get_micro_version());
  return version.c_str();
}

tureen_status tureen_pal_window_snapshot(tureen_window *w, tureen_snapshot_done done, void *ctx) {
  if (!known(w) || !done) return TUREEN_INVALID_ARGUMENT;
  // WebKit keeps the view alive until the callback, which runs on the main
  // loop even if the window is destroyed first (it then reports an error).
  auto token = g_snapshots.start(std::make_unique<Snapshot>(Snapshot{w->self, done, ctx, {}}));
  if (!token.valid()) return TUREEN_ERROR;
  webkit_web_view_get_snapshot(w->view.get(), WEBKIT_SNAPSHOT_REGION_VISIBLE, WEBKIT_SNAPSHOT_OPTIONS_NONE, nullptr,
                               on_snapshot, token.to_context());
  return TUREEN_OK;
}

tureen_status tureen_pal_webview_eval(tureen_window *w, const char *js, size_t len) {
  if (!known(w) || !js) return TUREEN_INVALID_ARGUMENT;
  webkit_web_view_evaluate_javascript(w->view.get(), js, static_cast<gssize>(len), nullptr, nullptr, nullptr, nullptr,
                                      nullptr);
  return TUREEN_OK;
}

tureen_status tureen_pal_webview_post(tureen_window *w, const uint8_t *json, size_t len) {
  if (!known(w) || !json) return TUREEN_INVALID_ARGUMENT;
  std::string js = "window.__tureen_recv&&window.__tureen_recv(";
  js.append(tureen::safety::pal_bytes(json, len));
  js += ");";
  return tureen_pal_webview_eval(w, js.data(), js.size());
}

tureen_status tureen_pal_reply(tureen_reply *token, const uint8_t *json, size_t len) {
  auto r = g_replies.take(token);
  auto *w = r ? g_windows.get(r->window) : nullptr;
  if (!w || !w->replies.erase(token)) return TUREEN_INVALID_ARGUMENT;
  GBytes *b = g_bytes_new(json, len);
  JSCValue *v = jsc_value_new_string_from_bytes(jsc_value_get_context(r->msg), b);
  g_bytes_unref(b);
  webkit_script_message_reply_return_value(r->reply, v);
  g_object_unref(v);
  return TUREEN_OK;
}

struct TureenSchemeStream {
  GInputStream parent_instance;
  tureen_scheme_read read = nullptr;
  tureen_scheme_release release = nullptr;
  void *ctx = nullptr;
  uint64_t offset = 0;
  uint64_t length = 0;
};
struct TureenSchemeStreamClass {
  GInputStreamClass parent_class;
};

static void tureen_scheme_stream_finalize(GObject *object);
static void tureen_scheme_stream_class_init(TureenSchemeStreamClass *klass);
static void tureen_scheme_stream_init(TureenSchemeStream *self);
// SAFETY: GLib generates the type registration and instance offsets for the
// two structures above. Their first members are the required parent types.
TUREEN_UNSAFE_BEGIN("GLib input stream type registration");
G_DEFINE_TYPE(TureenSchemeStream, tureen_scheme_stream, G_TYPE_INPUT_STREAM)
TUREEN_UNSAFE_END();

static void tureen_scheme_stream_finalize(GObject *object) {
  auto *s = G_TYPE_CHECK_INSTANCE_CAST(object, tureen_scheme_stream_get_type(), TureenSchemeStream);
  if (s->release) {
    s->release(s->ctx);
    s->release = nullptr;
    s->ctx = nullptr;
  }
  G_OBJECT_CLASS(tureen_scheme_stream_parent_class)->finalize(object);
}

static gssize tureen_scheme_stream_read_fn(GInputStream *stream, void *buffer, gsize count, GCancellable *cancellable,
                                           GError **error) {
  auto *s = G_TYPE_CHECK_INSTANCE_CAST(stream, tureen_scheme_stream_get_type(), TureenSchemeStream);
  if (g_cancellable_set_error_if_cancelled(cancellable, error)) return -1;
  if (!buffer && count) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "null buffer");
    return -1;
  }
  if (s->offset >= s->length) return 0;
  gsize want = count;
  uint64_t remaining = s->length - s->offset;
  if (want > remaining) want = static_cast<gsize>(remaining);
  if (want > (64u << 10)) want = 64u << 10;
  if (!want) return 0;
  size_t got = s->read(s->ctx, s->offset, static_cast<uint8_t *>(buffer), want);
  if (!got || got > want) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "asset read failed");
    return -1;
  }
  s->offset += got;
  return static_cast<gssize>(got);
}

static void tureen_scheme_stream_class_init(TureenSchemeStreamClass *klass) {
  G_OBJECT_CLASS(klass)->finalize = tureen_scheme_stream_finalize;
  G_INPUT_STREAM_CLASS(klass)->read_fn = tureen_scheme_stream_read_fn;
}

static void tureen_scheme_stream_init(TureenSchemeStream *) {}

namespace {
void apply_scheme_response_headers(WebKitURISchemeResponse *resp, const char *mime, const char *headers) {
  const char *type = mime ? mime : "application/octet-stream";
  webkit_uri_scheme_response_set_content_type(resp, type);
  SoupMessageHeaders *h = soup_message_headers_new(SOUP_MESSAGE_HEADERS_RESPONSE);
  // set_http_headers replaces every header, Content-Type included.
  soup_message_headers_append(h, "Content-Type", type);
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
}
}  // namespace

const char *tureen_pal_scheme_url(tureen_scheme_request *token) {
  auto *r = g_requests.get(token);
  return r ? r->url.c_str() : nullptr;
}
const char *tureen_pal_scheme_method(tureen_scheme_request *token) {
  auto *r = g_requests.get(token);
  return r ? r->method.c_str() : nullptr;
}
const char *tureen_pal_scheme_header(tureen_scheme_request *token, const char *name) {
  auto *r = g_requests.get(token);
  if (!r || !name || !r->req) return nullptr;
  SoupMessageHeaders *h = webkit_uri_scheme_request_get_http_headers(r->req);
  return h ? soup_message_headers_get_one(h, name) : nullptr;
}

tureen_status tureen_pal_scheme_body(tureen_scheme_request *token, const uint8_t **data, size_t *len) {
  auto *r = g_requests.get(token);
  if (!r || !data || !len) return TUREEN_INVALID_ARGUMENT;
  if (!r->body_read) {
    r->body_read = true;
    GInputStream *in = webkit_uri_scheme_request_get_http_body(r->req);
    GByteArray *buf = g_byte_array_new();
    if (in) {
      std::array<guint8, 65536> chunk;
      gssize n;
      while ((n = g_input_stream_read(in, chunk.data(), chunk.size(), nullptr, nullptr)) > 0) {
        g_byte_array_append(buf, chunk.data(), static_cast<guint>(n));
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

tureen_status tureen_pal_scheme_finish(tureen_scheme_request *token, int status, const char *mime, const char *headers,
                                       const uint8_t *data, size_t len) {
  auto r = g_requests.take(token);
  auto *w = r ? g_windows.get(r->window) : nullptr;
  if (!w || !w->requests.erase(token)) return TUREEN_INVALID_ARGUMENT;
  GBytes *b = g_bytes_new(data, len);
  GInputStream *in = g_memory_input_stream_new_from_bytes(b);
  g_bytes_unref(b);
  WebKitURISchemeResponse *resp = webkit_uri_scheme_response_new(in, static_cast<gint64>(len));
  g_object_unref(in);
  webkit_uri_scheme_response_set_status(resp, static_cast<guint>(status), nullptr);
  apply_scheme_response_headers(resp, mime, headers);
  webkit_uri_scheme_request_finish_with_response(r->req, resp);
  g_object_unref(resp);
  return TUREEN_OK;
}

tureen_status tureen_pal_scheme_finish_stream(tureen_scheme_request *token, int status, const char *mime,
                                              const char *headers, uint64_t length, tureen_scheme_read read,
                                              void *ctx, tureen_scheme_release release) {
  if (!release) return TUREEN_INVALID_ARGUMENT;
  auto r = read ? g_requests.take(token) : nullptr;
  auto *w = r ? g_windows.get(r->window) : nullptr;
  if (!w || !w->requests.erase(token)) {
    release(ctx);
    return TUREEN_INVALID_ARGUMENT;
  }
  auto *stream = static_cast<TureenSchemeStream *>(g_object_new(tureen_scheme_stream_get_type(), nullptr));
  stream->read = read;
  stream->release = release;
  stream->ctx = ctx;
  stream->length = length;
  WebKitURISchemeResponse *resp =
      webkit_uri_scheme_response_new(G_INPUT_STREAM(stream), static_cast<gint64>(length));
  g_object_unref(stream);
  webkit_uri_scheme_response_set_status(resp, static_cast<guint>(status), nullptr);
  apply_scheme_response_headers(resp, mime, headers);
  webkit_uri_scheme_request_finish_with_response(r->req, resp);
  g_object_unref(resp);
  return TUREEN_OK;
}

tureen_status tureen_pal_scheme_fail(tureen_scheme_request *r, int status, const char *reason) {
  const char *text = reason ? reason : "";
  const std::string_view body(text);
  return tureen_pal_scheme_finish(r, status, "text/plain", nullptr, tureen::safety::pal_data(body), body.size());
}

}  // extern "C"
