#include "fake_pal.h"
#include "../src/pal/post_main.h"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string_view>
#include <utility>

struct tureen_window {
  int id;
  bool open = true;
  std::vector<std::string> evals;
  std::string title;
  int width = 0, height = 0;
  int x = 0, y = 0;
  int focus_count = 0;
  bool visible = true;
  std::string url;
  // Window chrome and state (P5a).
  int min_width = 0, min_height = 0;
  bool center = false, prevent_overflow = false, hidden_title = false, maximized = false;
  bool fullscreen = false, decorations = true;
  int title_bar_style = 0, theme = 0;
  std::string background_color;
  bool has_traffic_light_position = false;
  int traffic_light_x = 0, traffic_light_y = 0;
  int drag_calls = 0;
};
struct tureen_reply {
  int ticket;
  tureen_window *w;
};
struct tureen_scheme_request {
  int ticket;
  tureen_window *w;
  std::string method, url, body;
  bool body_supported;
  std::vector<std::pair<std::string, std::string>> headers;  // name, value
};

namespace {
tureen_pal_callbacks g_cb{};
std::vector<std::unique_ptr<tureen_window>> g_windows;
std::map<int, std::optional<std::string>> g_replies;
std::map<int, std::optional<fake::Response>> g_responses;
std::set<tureen_reply *> g_live_replies;
std::set<tureen_scheme_request *> g_live_requests;
int g_ticket = 1;
int64_t g_now = 1000000000;
std::vector<fake::Rect> g_screens;  // empty: one 1920x1080 screen at 0,0
struct Timer {
  int64_t due;
  tureen_main_fn fn;
  void *arg;
};
std::map<uint64_t, Timer> g_timers;
uint64_t g_next_timer = 1;
// Never destroyed: detached worker threads in the modules may still post
// while the test process runs its static destructors at exit.
std::mutex &g_m = *new std::mutex;
std::condition_variable &g_cv = *new std::condition_variable;
using Posted = std::deque<std::function<void()>>;
Posted &g_posted = *new Posted;
int g_quit = -1;
std::function<void()> g_snapshot_completion;
bool g_scheme = false;
tureen_status g_start_drag_status = TUREEN_OK;
tureen_status g_set_theme_status = TUREEN_OK;

const std::vector<fake::Rect> &screens() {
  static const std::vector<fake::Rect> kDefault = {{0, 0, 1920, 1080}};
  return g_screens.empty() ? kDefault : g_screens;
}

fake::Rect work_area_for(int x, int y, int width, int height) {
  const auto &all = screens();
  const fake::Rect *best = &all.front();
  double best_score = -1e18;
  for (const auto &s : all) {
    long long inter_w = std::max(0, std::min(x + width, s.x + s.width) - std::max(x, s.x));
    long long inter_h = std::max(0, std::min(y + height, s.y + s.height) - std::max(y, s.y));
    double area = static_cast<double>(inter_w) * inter_h;
    double dx = (s.x + s.width / 2.0) - (x + width / 2.0);
    double dy = (s.y + s.height / 2.0) - (y + height / 2.0);
    double score = area > 0 ? area : -(dx * dx + dy * dy);
    if (score > best_score) {
      best_score = score;
      best = &s;
    }
  }
  return *best;
}

void clamp_window(tureen_window *w) {
  if (!w || !w->prevent_overflow) return;
  fake::Rect area = work_area_for(w->x, w->y, w->width, w->height);
  if (w->width > area.width) w->width = area.width;
  if (w->height > area.height) w->height = area.height;
  w->x = std::clamp(w->x, area.x, area.x + area.width - w->width);
  w->y = std::clamp(w->y, area.y, area.y + area.height - w->height);
}

void geometry_changed(tureen_window *w) {
  if (g_cb.on_window_geometry) g_cb.on_window_geometry(g_cb.ctx, w);
}
}  // namespace

namespace fake {

std::function<void()> last_snapshot_completion() { return g_snapshot_completion; }

void reset() {
  g_snapshot_completion = {};
  for (auto *r : g_live_replies) delete r;
  for (auto *r : g_live_requests) delete r;
  g_live_replies.clear();
  g_live_requests.clear();
  g_windows.clear();
  g_replies.clear();
  g_responses.clear();
  g_timers.clear();
  Posted discarded;
  {
    std::lock_guard<std::mutex> l(g_m);
    discarded.swap(g_posted);
  }
  g_quit = -1;
  g_scheme = false;
  g_start_drag_status = TUREEN_OK;
  g_set_theme_status = TUREEN_OK;
  g_screens.clear();
  g_cb = {};
  reset_modules();
}

tureen_window *window(size_t i) { return i < g_windows.size() ? g_windows[i].get() : nullptr; }
size_t windows_open() {
  size_t n = 0;
  for (auto &w : g_windows) n += w->open;
  return n;
}

int send(tureen_window *w, const std::string &msg, const char *origin) {
  int t = g_ticket++;
  g_replies[t] = std::nullopt;
  auto *r = new tureen_reply{t, w};
  g_live_replies.insert(r);
  g_cb.on_message(g_cb.ctx, w, origin, reinterpret_cast<const uint8_t *>(msg.data()), msg.size(), r);
  return t;
}
std::optional<std::string> reply(int t) {
  auto it = g_replies.find(t);
  return it == g_replies.end() ? std::nullopt : it->second;
}

int request(tureen_window *w, const std::string &method, const std::string &url, const std::string &body,
            bool body_supported, const std::string &headers) {
  int t = g_ticket++;
  g_responses[t] = std::nullopt;
  auto *r = new tureen_scheme_request{t, w, method, url, body, body_supported, {}};
  size_t pos = 0;
  while (pos < headers.size()) {
    size_t nl = headers.find('\n', pos);
    if (nl == std::string::npos) nl = headers.size();
    std::string line = headers.substr(pos, nl - pos);
    size_t colon = line.find(':');
    if (colon != std::string::npos) {
      std::string value = line.substr(colon + 1);
      if (!value.empty() && value[0] == ' ') value.erase(0, 1);
      r->headers.emplace_back(line.substr(0, colon), std::move(value));
    }
    pos = nl + 1;
  }
  g_live_requests.insert(r);
  g_cb.on_scheme(g_cb.ctx, w, r);
  return t;
}
std::optional<Response> response(int t) {
  auto it = g_responses.find(t);
  return it == g_responses.end() ? std::nullopt : it->second;
}

void drain_once(int wait_ms) {
  Posted batch;
  {
    std::unique_lock<std::mutex> l(g_m);
    g_cv.wait_for(l, std::chrono::milliseconds(wait_ms), [] { return !g_posted.empty(); });
    batch.swap(g_posted);
  }
  for (auto &call : batch) call();
}

void advance(uint32_t ms) {
  int64_t target = g_now + static_cast<int64_t>(ms) * 1000000;
  for (;;) {
    auto next = g_timers.end();
    for (auto it = g_timers.begin(); it != g_timers.end(); ++it)
      if (it->second.due <= target && (next == g_timers.end() || it->second.due < next->second.due)) next = it;
    if (next == g_timers.end()) break;
    Timer t = next->second;
    g_timers.erase(next);
    if (t.due > g_now) g_now = t.due;
    t.fn(t.arg);
  }
  g_now = target;
}

size_t timers_pending() { return g_timers.size(); }
size_t replies_pending() { return g_live_replies.size(); }
size_t requests_pending() { return g_live_requests.size(); }
std::vector<std::string> evaluated(tureen_window *w) { return w->evals; }
bool navigate_allowed(tureen_window *w, const char *url) { return g_cb.on_navigate(g_cb.ctx, w, url) != 0; }

bool request_close(tureen_window *w) {
  if (!w || !w->open) return true;
  return !g_cb.on_close_request || g_cb.on_close_request(g_cb.ctx, w) != 0;
}

void force_close(tureen_window *w) {
  if (!w->open) return;
  w->open = false;
  g_cb.on_close(g_cb.ctx, w);
  // Like a real PAL: pending replies and requests of the window are dropped.
  for (auto it = g_live_replies.begin(); it != g_live_replies.end();) {
    if ((*it)->w == w) {
      delete *it;
      it = g_live_replies.erase(it);
    } else {
      ++it;
    }
  }
  for (auto it = g_live_requests.begin(); it != g_live_requests.end();) {
    if ((*it)->w == w) {
      delete *it;
      it = g_live_requests.erase(it);
    } else {
      ++it;
    }
  }
}

void close(tureen_window *w) {
  if (request_close(w)) force_close(w);
}

bool request_quit() { return !g_cb.on_quit_request || g_cb.on_quit_request(g_cb.ctx) != 0; }
void new_document(tureen_window *w) { g_cb.on_document(g_cb.ctx, w); }
std::string title(tureen_window *w) { return w ? w->title : std::string(); }
int focus_count(tureen_window *w) { return w ? w->focus_count : 0; }
bool visible(tureen_window *w) { return w && w->visible; }
std::string url(tureen_window *w) { return w ? w->url : std::string(); }
int quit_code() { return g_quit; }
void clear_results() {
  for (auto it = g_replies.begin(); it != g_replies.end();) it = it->second ? g_replies.erase(it) : std::next(it);
  for (auto it = g_responses.begin(); it != g_responses.end();)
    it = it->second ? g_responses.erase(it) : std::next(it);
}

Chrome chrome(tureen_window *w) {
  Chrome c;
  if (!w) return c;
  c.min_width = w->min_width;
  c.min_height = w->min_height;
  c.center = w->center;
  c.hidden_title = w->hidden_title;
  c.prevent_overflow = w->prevent_overflow;
  c.maximized = w->maximized;
  c.title_bar_style = w->title_bar_style;
  c.theme = w->theme;
  c.background_color = w->background_color;
  c.has_traffic_light_position = w->has_traffic_light_position;
  c.traffic_light_x = w->traffic_light_x;
  c.traffic_light_y = w->traffic_light_y;
  return c;
}

Rect geometry(tureen_window *w) { return w ? Rect{w->x, w->y, w->width, w->height} : Rect{}; }
bool maximized(tureen_window *w) { return w && w->maximized; }

void move_window(tureen_window *w, int x, int y) {
  if (!w) return;
  w->x = x;
  w->y = y;
  clamp_window(w);
  geometry_changed(w);
}

void resize_window(tureen_window *w, int width, int height) {
  if (!w) return;
  w->width = width;
  w->height = height;
  clamp_window(w);
  geometry_changed(w);
}

void set_maximized(tureen_window *w, bool on) {
  if (!w) return;
  w->maximized = on;
  geometry_changed(w);
}

void set_fullscreen(tureen_window *w, bool fullscreen) {
  if (w) w->fullscreen = fullscreen;
}
void set_decorations(tureen_window *w, bool decorations) {
  if (w) w->decorations = decorations;
}
int start_drag_calls(tureen_window *w) { return w ? w->drag_calls : 0; }
void set_start_drag_status(tureen_status status) { g_start_drag_status = status; }
void set_theme_status(tureen_status status) { g_set_theme_status = status; }
void reset_screens() { g_screens.clear(); }
void add_screen(int x, int y, int width, int height) { g_screens.push_back(Rect{x, y, width, height}); }

}  // namespace fake

bool tureen::pal::post_owned(std::function<void()> call) {
  if (!call) return false;
  {
    std::lock_guard<std::mutex> l(g_m);
    g_posted.push_back(std::move(call));
  }
  g_cv.notify_all();
  return true;
}

extern "C" {

tureen_status tureen_pal_init(const tureen_pal_callbacks *cb) {
  if (!cb) return TUREEN_INVALID_ARGUMENT;
  g_cb = *cb;
  return TUREEN_OK;
}
int tureen_pal_run(void) { return g_quit < 0 ? 0 : g_quit; }
void tureen_pal_quit(int code) { g_quit = code; }
tureen_status tureen_pal_post_main(tureen_main_fn fn, void *arg) {
  if (!fn) return TUREEN_INVALID_ARGUMENT;
  return tureen::pal::post_owned([fn, arg] { fn(arg); }) ? TUREEN_OK : TUREEN_ERROR;
}
uint64_t tureen_pal_timer_start(uint32_t ms, tureen_main_fn fn, void *arg) {
  uint64_t id = g_next_timer++;
  g_timers[id] = Timer{g_now + static_cast<int64_t>(ms) * 1000000, fn, arg};
  return id;
}
void tureen_pal_timer_cancel(uint64_t t) { g_timers.erase(t); }
int64_t tureen_pal_now_ns(void) { return g_now; }
tureen_status tureen_pal_scheme_register(const char *scheme) {
  if (g_scheme) return TUREEN_ERROR;
  g_scheme = scheme && *scheme;
  return g_scheme ? TUREEN_OK : TUREEN_INVALID_ARGUMENT;
}
tureen_status tureen_pal_window_create(const tureen_window_desc *d, tureen_window **out) {
  if (!d || !out) return TUREEN_INVALID_ARGUMENT;
  g_windows.push_back(std::make_unique<tureen_window>());
  tureen_window *w = g_windows.back().get();
  w->id = static_cast<int>(g_windows.size());
  w->title = d->title ? d->title : "";
  w->width = d->width;
  w->height = d->height;
  w->visible = !d->hidden;
  w->url = d->url ? d->url : "";
  w->min_width = d->min_width;
  w->min_height = d->min_height;
  w->center = d->center != 0;
  w->hidden_title = d->hidden_title != 0;
  w->prevent_overflow = d->prevent_overflow != 0;
  w->maximized = d->maximized != 0;
  w->title_bar_style = d->title_bar_style;
  w->theme = d->theme;
  w->background_color = d->background_color ? d->background_color : "";
  w->has_traffic_light_position = d->has_traffic_light_position != 0;
  w->traffic_light_x = d->traffic_light_x;
  w->traffic_light_y = d->traffic_light_y;
  if (d->has_position) {
    w->x = d->x;
    w->y = d->y;
  } else if (w->center) {
    fake::Rect area = work_area_for(0, 0, w->width, w->height);
    w->x = area.x + (area.width - w->width) / 2;
    w->y = area.y + (area.height - w->height) / 2;
  }
  clamp_window(w);
  *out = w;
  return TUREEN_OK;
}
tureen_status tureen_pal_window_close(tureen_window *w) {
  fake::force_close(w);
  return TUREEN_OK;
}
tureen_status tureen_pal_window_set_title(tureen_window *w, const char *title) {
  if (!w || !w->open || !title) return TUREEN_INVALID_ARGUMENT;
  w->title = title;
  return TUREEN_OK;
}
tureen_status tureen_pal_window_set_size(tureen_window *w, int width, int height) {
  if (!w || !w->open || width <= 0 || height <= 0) return TUREEN_INVALID_ARGUMENT;
  w->width = width;
  w->height = height;
  return TUREEN_OK;
}
tureen_status tureen_pal_window_set_theme(tureen_window *w, int theme) {
  if (!w || !w->open) return TUREEN_INVALID_ARGUMENT;
  if (theme != TUREEN_THEME_SYSTEM && theme != TUREEN_THEME_LIGHT && theme != TUREEN_THEME_DARK)
    return TUREEN_INVALID_ARGUMENT;
  if (g_set_theme_status != TUREEN_OK) return g_set_theme_status;
  w->theme = theme;
  return TUREEN_OK;
}
tureen_status tureen_pal_window_get_size(tureen_window *w, int *width, int *height) {
  if (!w || !width || !height) return TUREEN_INVALID_ARGUMENT;
  *width = w->width;
  *height = w->height;
  return TUREEN_OK;
}
tureen_status tureen_pal_window_focus(tureen_window *w) {
  if (!w || !w->open) return TUREEN_INVALID_ARGUMENT;
  w->focus_count++;
  w->visible = true;
  return TUREEN_OK;
}
tureen_status tureen_pal_window_set_visible(tureen_window *w, int visible) {
  if (!w || !w->open) return TUREEN_INVALID_ARGUMENT;
  w->visible = visible != 0;
  return TUREEN_OK;
}

tureen_status tureen_pal_window_get_position(tureen_window *w, int *x, int *y) {
  if (!w || !x || !y) return TUREEN_INVALID_ARGUMENT;
  *x = w->x;
  *y = w->y;
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_position(tureen_window *w, int x, int y) {
  if (!w || !w->open) return TUREEN_INVALID_ARGUMENT;
  w->x = x;
  w->y = y;
  clamp_window(w);
  return TUREEN_OK;
}

tureen_status tureen_pal_window_start_drag(tureen_window *w) {
  if (!w || !w->open) return TUREEN_INVALID_ARGUMENT;
  w->drag_calls++;
  return g_start_drag_status;
}

tureen_status tureen_pal_window_set_maximized(tureen_window *w, int maximized) {
  if (!w || !w->open) return TUREEN_INVALID_ARGUMENT;
  w->maximized = maximized != 0;
  return TUREEN_OK;
}

tureen_status tureen_pal_window_get_maximized(tureen_window *w, int *maximized) {
  if (!w || !maximized) return TUREEN_INVALID_ARGUMENT;
  *maximized = w->maximized ? 1 : 0;
  return TUREEN_OK;
}

tureen_status tureen_pal_window_get_fullscreen(tureen_window *w, int *fullscreen) {
  if (!w || !fullscreen) return TUREEN_INVALID_ARGUMENT;
  *fullscreen = w->fullscreen ? 1 : 0;
  return TUREEN_OK;
}

tureen_status tureen_pal_window_get_decorations(tureen_window *w, int *decorations) {
  if (!w || !decorations) return TUREEN_INVALID_ARGUMENT;
  *decorations = w->decorations ? 1 : 0;
  return TUREEN_OK;
}

tureen_status tureen_pal_screen_work_area(int x, int y, int width, int height, int *area_x, int *area_y,
                                          int *area_width, int *area_height) {
  if (!area_x || !area_y || !area_width || !area_height) return TUREEN_INVALID_ARGUMENT;
  fake::Rect area = work_area_for(x, y, width, height);
  *area_x = area.x;
  *area_y = area.y;
  *area_width = area.width;
  *area_height = area.height;
  return TUREEN_OK;
}
tureen_status tureen_pal_webview_post(tureen_window *w, const uint8_t *json, size_t len) {
  if (!w || !w->open) return TUREEN_INVALID_ARGUMENT;
  w->evals.emplace_back(reinterpret_cast<const char *>(json), len);
  return TUREEN_OK;
}
const char *tureen_pal_webview_version(void) { return "fake"; }

tureen_status tureen_pal_window_snapshot(tureen_window *w, tureen_snapshot_done done, void *ctx) {
  if (!w || !w->open || !done) return TUREEN_INVALID_ARGUMENT;
  static const uint8_t kPng[] = {0x89, 'P', 'N', 'G'};
  auto complete = [done, ctx] { done(ctx, TUREEN_OK, kPng, sizeof kPng); };
  g_snapshot_completion = complete;
  complete();  // synchronous in the fake
  return TUREEN_OK;
}
tureen_status tureen_pal_webview_eval(tureen_window *w, const char *js, size_t len) {
  return tureen_pal_webview_post(w, reinterpret_cast<const uint8_t *>(js), len);
}
tureen_status tureen_pal_reply(tureen_reply *r, const uint8_t *json, size_t len) {
  if (!g_live_replies.erase(r)) {
    // Answering a dropped or already answered reply is a core bug.
    std::fprintf(stderr, "fake PAL: reply to an invalid handle\n");
    std::abort();
  }
  g_replies[r->ticket] = std::string(reinterpret_cast<const char *>(json), len);
  delete r;
  return TUREEN_OK;
}
const char *tureen_pal_scheme_url(tureen_scheme_request *r) { return r->url.c_str(); }
const char *tureen_pal_scheme_method(tureen_scheme_request *r) { return r->method.c_str(); }
const char *tureen_pal_scheme_header(tureen_scheme_request *r, const char *name) {
  if (!r || !name) return nullptr;
  auto same = [](std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++)
      if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    return true;
  };
  for (const auto &h : r->headers)
    if (same(h.first, name)) return h.second.c_str();
  return nullptr;
}
tureen_status tureen_pal_scheme_body(tureen_scheme_request *r, const uint8_t **d, size_t *n) {
  if (!r->body_supported) return TUREEN_UNSUPPORTED;
  *d = reinterpret_cast<const uint8_t *>(r->body.data());
  *n = r->body.size();
  return TUREEN_OK;
}
tureen_status tureen_pal_scheme_finish(tureen_scheme_request *r, int status, const char *mime, const char *headers,
                                       const uint8_t *data, size_t len) {
  if (!g_live_requests.erase(r)) {
    std::fprintf(stderr, "fake PAL: finish on an invalid request\n");
    std::abort();
  }
  fake::Response resp;
  resp.status = status;
  resp.mime = mime ? mime : "";
  resp.headers = headers ? headers : "";
  if (len) resp.body.assign(reinterpret_cast<const char *>(data), len);
  g_responses[r->ticket] = resp;
  delete r;
  return TUREEN_OK;
}
tureen_status tureen_pal_scheme_finish_stream(tureen_scheme_request *r, int status, const char *mime,
                                              const char *headers, uint64_t length, tureen_scheme_read read,
                                              void *ctx, tureen_scheme_release release) {
  if (!release) return TUREEN_INVALID_ARGUMENT;
  if (!r) {
    release(ctx);
    std::fprintf(stderr, "fake PAL: finish_stream on an invalid request\n");
    std::abort();
  }
  if (!read || !g_live_requests.erase(r)) {
    release(ctx);
    delete r;
    return TUREEN_INVALID_ARGUMENT;
  }
  fake::Response resp;
  resp.status = status;
  resp.mime = mime ? mime : "";
  resp.headers = headers ? headers : "";
  resp.streamed = true;
  resp.body.resize(static_cast<size_t>(length));
  uint64_t off = 0;
  while (off < length) {
    uint8_t chunk[65536];
    size_t want = static_cast<size_t>(std::min<uint64_t>(sizeof chunk, length - off));
    size_t got = read(ctx, off, chunk, want);
    if (got == 0 || got > want) {
      release(ctx);
      delete r;
      return TUREEN_ERROR;
    }
    std::memcpy(&resp.body[static_cast<size_t>(off)], chunk, got);
    off += got;
  }
  int ticket = r->ticket;
  release(ctx);
  delete r;
  g_responses[ticket] = std::move(resp);
  return TUREEN_OK;
}
tureen_status tureen_pal_scheme_fail(tureen_scheme_request *r, int status, const char *reason) {
  return tureen_pal_scheme_finish(r, status, "text/plain", nullptr, reinterpret_cast<const uint8_t *>(reason),
                                  reason ? std::strlen(reason) : 0);
}
}
