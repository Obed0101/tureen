// Fake standard-module services: scripted answers, recorded calls.
#include <cstring>
#include <deque>
#include <map>
#include <memory>

#include "fake_pal.h"
#include "../src/pal/post_main.h"

namespace {
tureen_pal_module_callbacks g_mcb{};
std::deque<std::vector<std::string>> g_file_answers;
std::deque<int> g_message_answers;
std::deque<std::string> g_popup_answers;
std::string g_dialog_title;
struct DialogCopy {
  tureen_file_dialog d{};
  std::string title, path, name;
};
DialogCopy g_last;
std::map<int, std::string> g_clip;
std::vector<std::string> g_uris;
std::optional<std::string> g_accent;
int g_note_state = 1;
std::vector<std::string> g_notes;
uint64_t g_next_note = 1;
std::map<tureen_window *, std::vector<fake::MenuItemView>> g_menus;
std::map<tureen_window *, bool> g_drop;
bool g_tray = false;
std::string g_tray_tip;
std::function<fake::HttpReply(const fake::HttpCall &)> g_http;
std::vector<fake::HttpCall> g_calls;
uint64_t g_next_http = 1;
int g_single = 0;
std::vector<std::string> g_single_urls;
tureen_open_urls_fn g_open_urls = nullptr;
void *g_open_ctx = nullptr;

// Runs `f` on the next drain, like an asynchronous platform answer.
void later(std::function<void()> f) {
  tureen::pal::post_owned(std::move(f));
}
}  // namespace

namespace fake {

void reset_modules() {
  g_mcb = {};
  g_single = 0;
  g_single_urls.clear();
  g_open_urls = nullptr;
  g_open_ctx = nullptr;
  g_file_answers.clear();
  g_message_answers.clear();
  g_popup_answers.clear();
  g_dialog_title.clear();
  g_last = {};
  g_clip.clear();
  g_uris.clear();
  g_accent.reset();
  g_note_state = 1;
  g_notes.clear();
  g_next_note = 1;
  g_menus.clear();
  g_drop.clear();
  g_tray = false;
  g_tray_tip.clear();
  g_http = nullptr;
  g_calls.clear();
}
void next_file_dialog(std::vector<std::string> paths) { g_file_answers.push_back(std::move(paths)); }
void next_message_answer(int a) { g_message_answers.push_back(a); }
void next_popup_choice(std::string id) { g_popup_answers.push_back(std::move(id)); }
const tureen_file_dialog *last_file_dialog() { return &g_last.d; }
std::string last_dialog_title() { return g_dialog_title; }
std::string clipboard(tureen_clip_kind k) { return g_clip[k]; }
void set_clipboard(tureen_clip_kind k, std::string d) { g_clip[k] = std::move(d); }
std::vector<std::string> opened_uris() { return g_uris; }
void set_accent(std::optional<std::string> accent) { g_accent = std::move(accent); }
void set_notification_state(int s) { g_note_state = s; }
std::vector<std::string> notifications() { return g_notes; }
void click_notification(uint64_t id) {
  if (g_mcb.on_notification_click) g_mcb.on_notification_click(g_mcb.ctx, id);
}
namespace {
void copy_menu_items(const tureen_menu_item *items, size_t count, std::vector<fake::MenuItemView> &out) {
  for (size_t i = 0; i < count; i++) {
    fake::MenuItemView v;
    v.id = items[i].id ? items[i].id : "";
    v.label = items[i].label ? items[i].label : "";
    v.accelerator = items[i].accelerator ? items[i].accelerator : "";
    v.role = items[i].role ? items[i].role : "";
    v.enabled = items[i].enabled != 0;
    v.checked = items[i].checked;
    v.submenu = items[i].items != nullptr;
    if (v.submenu) copy_menu_items(items[i].items, items[i].count, v.items);
    out.push_back(std::move(v));
  }
}
}  // namespace
std::vector<fake::MenuItemView> menu_tree(tureen_window *w) {
  return g_menus.count(w) ? g_menus[w] : std::vector<fake::MenuItemView>{};
}
size_t menu_size(tureen_window *w) { return g_menus.count(w) ? g_menus[w].size() : 0; }
void click_menu(tureen_window *w, const std::string &id) {
  if (g_mcb.on_menu) g_mcb.on_menu(g_mcb.ctx, w, id.c_str());
}
bool drop_enabled(tureen_window *w) { return g_drop.count(w) && g_drop[w]; }
void drop(tureen_window *w, const std::vector<std::string> &paths) {
  if (!drop_enabled(w) || !g_mcb.on_drop) return;
  std::vector<const char *> p;
  for (const auto &s : paths) p.push_back(s.c_str());
  g_mcb.on_drop(g_mcb.ctx, w, p.data(), p.size());
}

namespace {
void drag_phase(tureen_window *w, int phase, const std::vector<std::string> &paths, fake::DragPosition at) {
  if (!drop_enabled(w)) return;
  auto cb = phase == 0   ? g_mcb.on_drag_enter
            : phase == 1 ? g_mcb.on_drag_over
                         : g_mcb.on_drag_leave;
  if (!cb) return;
  std::vector<const char *> p;
  for (const auto &s : paths) p.push_back(s.c_str());
  cb(g_mcb.ctx, w, p.data(), p.size(), at.valid ? 1 : 0, at.x, at.y);
}
}  // namespace

void drag_enter(tureen_window *w, const std::vector<std::string> &paths, fake::DragPosition at) {
  drag_phase(w, 0, paths, at);
}
void drag_over(tureen_window *w, const std::vector<std::string> &paths, fake::DragPosition at) {
  drag_phase(w, 1, paths, at);
}
void drag_leave(tureen_window *w, fake::DragPosition at) { drag_phase(w, 2, {}, at); }

bool tray_visible() { return g_tray; }
std::string tray_tooltip() { return g_tray_tip; }
void click_tray() {
  if (g_mcb.on_tray_click) g_mcb.on_tray_click(g_mcb.ctx);
}
void set_http(std::function<HttpReply(const HttpCall &)> h) { g_http = std::move(h); }
std::vector<HttpCall> http_calls() { return g_calls; }
void set_single_instance(int result) { g_single = result; }
std::vector<std::string> single_instance_urls() { return g_single_urls; }
void forward_urls(const std::vector<std::string> &urls) {
  std::vector<const char *> p;
  for (const auto &u : urls) p.push_back(u.c_str());
  if (g_open_urls) g_open_urls(g_open_ctx, p.data(), p.size());
}

}  // namespace fake

extern "C" {

int tureen_pal_single_instance(const char *, const char *const *urls, size_t count, tureen_open_urls_fn fn,
                               void *ctx) {
  g_single_urls.assign(urls, urls + count);
  if (g_single == 0) {
    g_open_urls = fn;
    g_open_ctx = ctx;
  }
  return g_single;
}

void tureen_pal_set_module_callbacks(const tureen_pal_module_callbacks *cb) {
  g_mcb = cb ? *cb : tureen_pal_module_callbacks{};
}

tureen_status tureen_pal_dialog_file(tureen_window *w, const tureen_file_dialog *d, tureen_file_dialog_done done,
                                     void *ctx) {
  if (!w || !d || !done) return TUREEN_INVALID_ARGUMENT;
  g_last.title = d->title ? d->title : "";
  g_last.path = d->default_path ? d->default_path : "";
  g_last.name = d->default_name ? d->default_name : "";
  g_last.d = *d;
  g_last.d.title = g_last.title.c_str();
  g_last.d.default_path = g_last.path.c_str();
  g_last.d.default_name = g_last.name.c_str();
  g_last.d.filters = nullptr;  // not kept beyond the call
  g_dialog_title = g_last.title;
  std::vector<std::string> answer;
  if (!g_file_answers.empty()) {
    answer = std::move(g_file_answers.front());
    g_file_answers.pop_front();
  }
  later([done, ctx, answer] {
    std::vector<const char *> p;
    for (const auto &s : answer) p.push_back(s.c_str());
    done(ctx, TUREEN_OK, p.data(), p.size());
  });
  return TUREEN_OK;
}

tureen_status tureen_pal_dialog_message(tureen_window *w, const char *title, const char *message,
                                        tureen_message_kind, int, tureen_message_done done, void *ctx) {
  if (!w || !message || !done) return TUREEN_INVALID_ARGUMENT;
  g_dialog_title = title ? title : "";
  int a = 0;
  if (!g_message_answers.empty()) {
    a = g_message_answers.front();
    g_message_answers.pop_front();
  }
  later([done, ctx, a] { done(ctx, TUREEN_OK, a); });
  return TUREEN_OK;
}

tureen_status tureen_pal_clipboard_read(tureen_clip_kind kind, tureen_clip_done done, void *ctx) {
  if (!done) return TUREEN_INVALID_ARGUMENT;
  std::string d = g_clip[kind];
  later([done, ctx, d] { done(ctx, TUREEN_OK, reinterpret_cast<const uint8_t *>(d.data()), d.size()); });
  return TUREEN_OK;
}

tureen_status tureen_pal_clipboard_write(tureen_clip_kind kind, const uint8_t *data, size_t len, const char *alt) {
  if (!data && len) return TUREEN_INVALID_ARGUMENT;
  g_clip.clear();
  g_clip[kind] = len ? std::string(reinterpret_cast<const char *>(data), len) : std::string();
  if (kind == TUREEN_CLIP_HTML && alt) g_clip[TUREEN_CLIP_TEXT] = alt;
  return TUREEN_OK;
}

tureen_status tureen_pal_open_uri(const char *uri) {
  if (!uri) return TUREEN_INVALID_ARGUMENT;
  g_uris.emplace_back(uri);
  return TUREEN_OK;
}

tureen_status tureen_pal_open_path(const char *path) {
  if (!path) return TUREEN_INVALID_ARGUMENT;
  g_uris.emplace_back(path);
  return TUREEN_OK;
}

tureen_status tureen_pal_reveal_path(const char *path) {
  if (!path) return TUREEN_INVALID_ARGUMENT;
  g_uris.emplace_back(std::string("reveal:") + path);
  return TUREEN_OK;
}

tureen_status tureen_pal_accent_color(char *out, size_t len) {
  if (!out || len < 8) return TUREEN_INVALID_ARGUMENT;
  if (!g_accent) return TUREEN_UNSUPPORTED;
  if (g_accent->size() != 7 || (*g_accent)[0] != '#') return TUREEN_ERROR;
  std::memcpy(out, g_accent->c_str(), 8);
  return TUREEN_OK;
}

int tureen_pal_notification_state(void) { return g_note_state; }

tureen_status tureen_pal_notification_show(const char *title, const char *body, uint64_t *id) {
  if (!title || !id) return TUREEN_INVALID_ARGUMENT;
  if (g_note_state < 0) return TUREEN_UNSUPPORTED;
  g_notes.push_back(std::string(title) + "|" + (body ? body : ""));
  *id = g_next_note++;
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_menu(tureen_window *w, const tureen_menu_item *items, size_t count) {
  if (!w || (!items && count)) return TUREEN_INVALID_ARGUMENT;
  std::vector<fake::MenuItemView> tree;
  fake::copy_menu_items(items, count, tree);
  g_menus[w] = std::move(tree);
  return TUREEN_OK;
}

tureen_status tureen_pal_window_popup_menu(tureen_window *w, const tureen_menu_item *items, size_t count,
                                           tureen_popup_done done, void *ctx) {
  if (!w || !items || !count || !done) return TUREEN_INVALID_ARGUMENT;
  std::string id;
  if (!g_popup_answers.empty()) {
    id = g_popup_answers.front();
    g_popup_answers.pop_front();
  }
  later([done, ctx, id] { done(ctx, TUREEN_OK, id.c_str()); });
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_drop(tureen_window *w, int enabled) {
  if (!w) return TUREEN_INVALID_ARGUMENT;
  g_drop[w] = enabled != 0;
  return TUREEN_OK;
}

tureen_status tureen_pal_tray_set(const char *tooltip, const uint8_t *, size_t, const tureen_menu_item *, size_t) {
  g_tray = true;
  g_tray_tip = tooltip ? tooltip : "";
  return TUREEN_OK;
}

tureen_status tureen_pal_tray_remove(void) {
  g_tray = false;
  return TUREEN_OK;
}

uint64_t tureen_pal_http_request(const tureen_http_request *r, tureen_http_done done, void *ctx) {
  if (!r || !r->url || !r->method || !done || !g_http) return 0;
  fake::HttpCall c{r->method, r->url, r->headers ? r->headers : "",
                   r->body_len ? std::string(reinterpret_cast<const char *>(r->body), r->body_len) : std::string()};
  g_calls.push_back(c);
  fake::HttpReply rep = g_http(c);
  size_t max = r->max_bytes;
  later([done, ctx, rep, max] {
    if (rep.status == TUREEN_OK && rep.body.size() > max)
      return done(ctx, TUREEN_ERROR, 0, "", nullptr, 0, "the response is larger than maxBytes");
    done(ctx, rep.status, rep.http_status, rep.headers.c_str(), reinterpret_cast<const uint8_t *>(rep.body.data()),
         rep.body.size(), rep.status == TUREEN_OK ? nullptr : rep.error.c_str());
  });
  return g_next_http++;
}

void tureen_pal_http_cancel(uint64_t) {}

}  // extern "C"
