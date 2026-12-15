// Deterministic in-memory PAL for unit tests and fuzzers. Time only moves
// with advance(); posted tasks run in drain(). Not thread-safe except for
// tureen_pal_post_main, like a real PAL.
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <functional>

#include "tureen/pal.h"
#include "tureen/pal_modules.h"

namespace fake {

struct Response {
  int status = 0;
  std::string mime, headers, body;
  bool streamed = false;
};

void reset();
tureen_window *window(size_t index = 0);  // windows in creation order
size_t windows_open();

// Message channel. Returns a ticket; reply(ticket) is set once answered.
int send(tureen_window *w, const std::string &msg, const char *origin = "tureen://app");
std::optional<std::string> reply(int ticket);
// Byte channel / assets.
int request(tureen_window *w, const std::string &method, const std::string &url, const std::string &body = {},
            bool body_supported = true, const std::string &headers = {});
std::optional<Response> response(int ticket);

// Runs posted main-thread tasks until `pred` holds or `ms` real time passes.
template <class P>
bool settle(P pred, int ms = 2000);
void drain_once(int wait_ms);  // waits up to wait_ms for one batch, then runs it
void advance(uint32_t ms);     // moves fake time, fires due timers
size_t timers_pending();
size_t replies_pending();
size_t requests_pending();
std::vector<std::string> evaluated(tureen_window *w);  // webview_post payloads
bool navigate_allowed(tureen_window *w, const char *url);
void close(tureen_window *w);     // user closes the window: asks, then force-closes
bool request_close(tureen_window *w);  // native close request; true: allowed
void force_close(tureen_window *w);    // the runtime-decided close
bool request_quit();                   // platform quit request; true: allowed
void new_document(tureen_window *w);
int quit_code();  // -1 until tureen_pal_quit
std::string title(tureen_window *w);
int focus_count(tureen_window *w);
bool visible(tureen_window *w);  // PAL state: created hidden, set_visible, focus
std::string url(tureen_window *w);  // initial URL of the window
void clear_results();  // forget answered tickets (long fuzz runs)

// ---- window chrome and state (P5a) ----
// What the runtime passed to tureen_pal_window_create.
struct Chrome {
  int min_width = 0, min_height = 0;
  bool center = false, hidden_title = false, prevent_overflow = false, maximized = false;
  int title_bar_style = 0, theme = 0;
  std::string background_color;
  bool has_traffic_light_position = false;
  int traffic_light_x = 0, traffic_light_y = 0;
};
Chrome chrome(tureen_window *w);
struct Rect {
  int x = 0, y = 0, width = 0, height = 0;
};
Rect geometry(tureen_window *w);  // position and content size
void move_window(tureen_window *w, int x, int y);            // user move, fires on_window_geometry
void resize_window(tureen_window *w, int width, int height);  // user resize, fires on_window_geometry
void set_maximized(tureen_window *w, bool maximized);
bool maximized(tureen_window *w);
void set_fullscreen(tureen_window *w, bool fullscreen);
void set_decorations(tureen_window *w, bool decorations);
// Window dragging (P5b): recorded calls and the status returned to the core.
int start_drag_calls(tureen_window *w);
void set_start_drag_status(tureen_status status);  // default TUREEN_OK
// The fake desktop: one screen (0, 0, 1920, 1080) by default.
void reset_screens();
void add_screen(int x, int y, int width, int height);

// ---- native surface PAL (fake_pal_surface.cpp) ----
struct SurfaceView {
  int width = 0, height = 0, format = 0, color_space = 0;
  double rect_x = 0, rect_y = 0, rect_w = 0, rect_h = 0, corner_radius = 0;
  bool visible = true;
  int z = 0, frames = 0;
  std::string last_frame;
};
void reset_surfaces();  // called by reset()
void set_surface_available(bool available, std::string reason = {});
int surfaces_created();
int surfaces_destroyed();
int surface_submit_calls();
int surface_submit_rejected();
std::vector<SurfaceView> surfaces();  // live surfaces in creation order

// ---- standard-module services (fake_pal_modules.cpp) ----
// Answers are queued before the call; dialogs answer on the next drain.
void next_file_dialog(std::vector<std::string> paths);  // empty: cancelled
void next_message_answer(int answer);
void next_popup_choice(std::string id);                 // "": dismissed
const tureen_file_dialog *last_file_dialog();            // valid until the next one
std::string last_dialog_title();
std::string clipboard(tureen_clip_kind kind);
void set_clipboard(tureen_clip_kind kind, std::string data);
std::vector<std::string> opened_uris();
void set_notification_state(int state);
std::vector<std::string> notifications();  // "title|body"
void click_notification(uint64_t id);
struct MenuItemView {
  std::string id, label, accelerator, role;
  bool enabled = true;
  int checked = -1;
  bool submenu = false;
  std::vector<MenuItemView> items;
};
std::vector<MenuItemView> menu_tree(tureen_window *w);  // the last menu set on the window
size_t menu_size(tureen_window *w);         // top-level items, 0: none
void click_menu(tureen_window *w, const std::string &id);  // w null: tray
bool drop_enabled(tureen_window *w);
void drop(tureen_window *w, const std::vector<std::string> &paths);
// Drag phases. A position is passed only when `valid` is set.
struct DragPosition {
  bool valid = false;
  int x = 0, y = 0;
};
void drag_enter(tureen_window *w, const std::vector<std::string> &paths, DragPosition at = {});
void drag_over(tureen_window *w, const std::vector<std::string> &paths, DragPosition at = {});
void drag_leave(tureen_window *w, DragPosition at = {});
// System accent color: null (unsupported) by default.
void set_accent(std::optional<std::string> accent);
bool tray_visible();
std::string tray_tooltip();
void click_tray();
struct HttpReply {
  tureen_status status = TUREEN_OK;
  int http_status = 200;
  std::string headers, body, error;
};
struct HttpCall {
  std::string method, url, headers, body;
};
void set_http(std::function<HttpReply(const HttpCall &)> handler);  // null: unsupported
std::vector<HttpCall> http_calls();
// Single instance: the result tureen_pal_single_instance returns, the URLs
// the last call passed, and a later launch forwarding URLs (main thread).
void set_single_instance(int result);
std::vector<std::string> single_instance_urls();
void forward_urls(const std::vector<std::string> &urls);
void reset_modules();  // called by reset()

template <class P>
bool settle(P pred, int ms) {
  for (int i = 0; i < ms; i++) {
    if (pred()) return true;
    drain_once(1);
  }
  return pred();
}

}  // namespace fake
