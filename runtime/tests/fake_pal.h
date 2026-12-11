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
};

void reset();
tureen_window *window(size_t index = 0);  // windows in creation order
size_t windows_open();

// Message channel. Returns a ticket; reply(ticket) is set once answered.
int send(tureen_window *w, const std::string &msg, const char *origin = "tureen://app");
std::optional<std::string> reply(int ticket);
// Byte channel / assets.
int request(tureen_window *w, const std::string &method, const std::string &url, const std::string &body = {},
            bool body_supported = true);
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
void close(tureen_window *w);     // user closes the window
void new_document(tureen_window *w);
int quit_code();  // -1 until tureen_pal_quit
std::string title(tureen_window *w);
int focus_count(tureen_window *w);
bool visible(tureen_window *w);  // PAL state: created hidden, set_visible, focus
std::string url(tureen_window *w);  // initial URL of the window
void clear_results();  // forget answered tickets (long fuzz runs)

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
size_t menu_size(tureen_window *w);         // top-level items, 0: none
void click_menu(tureen_window *w, const std::string &id);  // w null: tray
bool drop_enabled(tureen_window *w);
void drop(tureen_window *w, const std::vector<std::string> &paths);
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
