// E4 core, C++ (added 2026-12-10). Window + WebKitGTK + custom scheme + op
// registry. Modules are found in the `tureen_mods` linker section (static) or
// loaded with dlopen from TUREEN_MODULES. Mirrors ../zig/core.zig.
// Throwaway experiment code.
#include <dlfcn.h>
#include <unistd.h>
#include <webkit2/webkit2.h>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <string_view>

#include "api.h"
#include "index_html.h"  // generated: index_html[], index_html_len

extern "C" const tureen_module *const __start_tureen_mods[];
extern "C" const tureen_module *const __stop_tureen_mods[];

namespace {

long long now_ns() {
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return static_cast<long long>(t.tv_sec) * 1000000000LL + t.tv_nsec;
}

struct Op {
  const char *name;
  tureen_handler h;
};
std::array<Op, 128> ops;
size_t n_ops = 0;
std::array<const char *, 32> mod_names;
size_t n_mods = 0;
GtkWidget *window = nullptr;
GtkWidget *vbox = nullptr;
bool quit_after_reply = false;

}  // namespace

// The core's reply buffer: '1' or '0' followed by the reply text.
struct tureen_reply {
  std::string data;
  bool set = false;
};

namespace {

void register_op(const char *name, tureen_handler h) {
  if (n_ops < ops.size()) ops[n_ops++] = {name, h};
}

void reply_fn(tureen_reply *r, int ok, const uint8_t *data, size_t len) {
  r->data.assign(1, ok ? '1' : '0');
  r->data.append(reinterpret_cast<const char *>(data), len);
  r->set = true;
}

void *main_window() { return window; }
void *main_box() { return vbox; }

const tureen_api the_api = {1, &register_op, &reply_fn, &main_window, &main_box};

void init_module(const tureen_module *m) {
  if (m->abi != 1) return;
  m->init(&the_api);
  if (n_mods < mod_names.size()) mod_names[n_mods++] = m->name;
}

// ---- core ops (registered through the same ABI as modules) ----------------

void op_modules(const uint8_t *, size_t, tureen_reply *r) {
  std::string s;
  for (size_t i = 0; i < n_mods; i++) {
    if (i) s += ',';
    s += mod_names[i];
  }
  tureen::reply(&the_api, r, true, s);
}
void op_ping(const uint8_t *, size_t, tureen_reply *r) { tureen::reply(&the_api, r, true, "core"); }
void op_ready(const uint8_t *, size_t, tureen_reply *r) {
  std::printf("READY %lld\n", now_ns());
  std::fflush(stdout);
  tureen::reply(&the_api, r, true, "");
}
void op_result(const uint8_t *arg, size_t len, tureen_reply *r) {
  std::printf("RESULT %.*s\n", static_cast<int>(len), reinterpret_cast<const char *>(arg));
  std::fflush(stdout);
  tureen::reply(&the_api, r, true, "");
}
void op_done(const uint8_t *, size_t, tureen_reply *r) {
  quit_after_reply = true;
  tureen::reply(&the_api, r, true, "");
}

void init(const tureen_api *a) {
  a->register_op("core.modules", &op_modules);
  a->register_op("core.ping", &op_ping);
  a->register_op("core.ready", &op_ready);
  a->register_op("core.result", &op_result);
  a->register_op("core.done", &op_done);
}

}  // namespace

TUREEN_MODULE(core)

namespace {

// ---- WebKitGTK glue ---------------------------------------------------------

void on_scheme(WebKitURISchemeRequest *req, gpointer) {
  GInputStream *s = g_memory_input_stream_new_from_data(index_html, index_html_len, nullptr);
  webkit_uri_scheme_request_finish(req, s, index_html_len, "text/html");
  g_object_unref(s);
}

// Message: id \n op \n arg ; the id is not needed with reply-capable messages.
void dispatch(std::string_view m, tureen_reply *rep) {
  size_t nl1 = m.find('\n');
  size_t nl2 = nl1 == std::string_view::npos ? nl1 : m.find('\n', nl1 + 1);
  if (nl2 == std::string_view::npos) return tureen::reply(&the_api, rep, false, "bad_message");
  std::string_view op = m.substr(nl1 + 1, nl2 - nl1 - 1);
  std::string_view arg = m.substr(nl2 + 1);
  for (size_t i = 0; i < n_ops; i++) {
    if (op == ops[i].name) {
      ops[i].h(reinterpret_cast<const uint8_t *>(arg.data()), arg.size(), rep);
      if (!rep->set) tureen::reply(&the_api, rep, false, "no_reply");
      return;
    }
  }
  tureen::reply(&the_api, rep, false, "unknown_op");
}

gboolean on_msg(WebKitUserContentManager *, JSCValue *v, WebKitScriptMessageReply *reply, gpointer) {
  char *s = jsc_value_to_string(v);
  if (!s) return FALSE;
  tureen_reply rep;
  dispatch(s, &rep);
  g_free(s);
  JSCValue *r = jsc_value_new_string(jsc_value_get_context(v), rep.set ? rep.data.c_str() : "0");
  webkit_script_message_reply_return_value(reply, r);
  g_object_unref(r);
  if (quit_after_reply) gtk_main_quit();
  return TRUE;
}

void on_destroy(GtkWidget *, gpointer) { gtk_main_quit(); }

void load_dynamic(std::string_view list) {
  std::array<char, 4096> exe{};
  ssize_t n = readlink("/proc/self/exe", exe.data(), exe.size() - 1);
  if (n <= 0) std::exit(3);
  std::string dir(exe.data(), static_cast<size_t>(n));
  dir.erase(dir.rfind('/') + 1);
  while (!list.empty()) {
    size_t end = list.find(',');
    std::string_view name = list.substr(0, end);
    list = end == std::string_view::npos ? std::string_view{} : list.substr(end + 1);
    if (name.empty()) continue;
    std::string path = dir + "modules/libtureen_" + std::string(name) + ".so";
    std::string sym = "tureen_module_" + std::string(name);
    void *h = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!h) {
      std::fprintf(stderr, "dlopen: %s\n", dlerror());
      std::exit(3);
    }
    auto *m = static_cast<const tureen_module *>(dlsym(h, sym.c_str()));
    if (!m) {
      std::fprintf(stderr, "dlsym: %s\n", sym.c_str());
      std::exit(3);
    }
    init_module(m);
  }
}

}  // namespace

int main() {
  long long t0 = now_ns();
  gtk_init(nullptr, nullptr);
  long long t1 = now_ns();
  // Static modules: every entry the linker placed in the section.
  for (const tureen_module *const *p = __start_tureen_mods; p < __stop_tureen_mods; p++) init_module(*p);
  if (const char *list = std::getenv("TUREEN_MODULES")) load_dynamic(list);
  long long t2 = now_ns();

  const char *mode = std::getenv("TUREEN_BENCH");
  if (mode && std::strcmp(mode, "init") == 0) {
    std::printf("INIT %lld %lld %d\n", t1 - t0, t2 - t1, static_cast<int>(n_mods));
    return 0;
  }

  webkit_web_context_register_uri_scheme(webkit_web_context_get_default(), "tureen", on_scheme, nullptr, nullptr);
  WebKitUserContentManager *ucm = webkit_user_content_manager_new();
  g_signal_connect(ucm, "script-message-with-reply-received::tureen", G_CALLBACK(on_msg), nullptr);
  webkit_user_content_manager_register_script_message_handler_with_reply(ucm, "tureen", nullptr);

  window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  gtk_window_set_default_size(GTK_WINDOW(window), 800, 600);
  vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_container_add(GTK_CONTAINER(window), vbox);
  GtkWidget *wv = webkit_web_view_new_with_user_content_manager(ucm);
  gtk_box_pack_start(GTK_BOX(vbox), wv, TRUE, TRUE, 0);
  g_signal_connect(window, "destroy", G_CALLBACK(on_destroy), nullptr);
  webkit_web_view_load_uri(WEBKIT_WEB_VIEW(wv), "tureen://app/index.html");
  gtk_widget_show_all(window);
  gtk_main();
  return 0;
}
