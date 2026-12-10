// E1 candidate: C++ core on the WebKitGTK 4.1 C API (called directly; no
// C++ wrapper library). Same behavior as the C, Zig and Rust prototypes.
// Uses ordinary C++17 (string_view, chrono, lambdas); no exceptions or RTTI.
// Not production code.
#include <webkit2/webkit2.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include "index_html.h" // generated: index_html[], index_html_len

namespace {

struct App {
  bool ram_mode = false;
};

long long now_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Returns true when the app should quit.
bool handle(const App &app, std::string_view msg) {
  if (msg == "ready") {
    std::printf("READY %lld\n", now_ns());
  } else if (msg.substr(0, 7) == "result:") {
    std::string body(msg.substr(7));
    std::printf("RESULT %s\n", body.c_str());
  } else if (msg == "done") {
    return !app.ram_mode;
  }
  std::fflush(stdout);
  return false;
}

} // namespace

int main(int argc, char **argv) {
  gtk_init(&argc, &argv);
  static App app;
  const char *env = std::getenv("TUREEN_BENCH");
  std::string mode = env ? env : "startup";
  app.ram_mode = mode == "ram";

  webkit_web_context_register_uri_scheme(
      webkit_web_context_get_default(), "tureen",
      [](WebKitURISchemeRequest *req, gpointer) {
        GInputStream *s = g_memory_input_stream_new_from_data(index_html, index_html_len, nullptr);
        webkit_uri_scheme_request_finish(req, s, index_html_len, "text/html");
        g_object_unref(s);
      },
      nullptr, nullptr);

  WebKitUserContentManager *ucm = webkit_user_content_manager_new();
  using MsgFn = gboolean (*)(WebKitUserContentManager *, JSCValue *, WebKitScriptMessageReply *, gpointer);
  MsgFn on_msg = [](WebKitUserContentManager *, JSCValue *v, WebKitScriptMessageReply *reply, gpointer) -> gboolean {
    char *s = jsc_value_to_string(v);
    bool quit = handle(app, s);
    JSCValue *r = jsc_value_new_string(jsc_value_get_context(v), "ok");
    webkit_script_message_reply_return_value(reply, r);
    g_object_unref(r);
    g_free(s);
    if (quit) gtk_main_quit();
    return TRUE;
  };
  g_signal_connect(ucm, "script-message-with-reply-received::tureen", G_CALLBACK(on_msg), nullptr);
  webkit_user_content_manager_register_script_message_handler_with_reply(ucm, "tureen", nullptr);

  GtkWidget *win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  gtk_window_set_default_size(GTK_WINDOW(win), 800, 600);
  GtkWidget *wv = webkit_web_view_new_with_user_content_manager(ucm);
  gtk_container_add(GTK_CONTAINER(win), wv);
  g_signal_connect(win, "destroy", G_CALLBACK(gtk_main_quit), nullptr);

  std::string url = "tureen://app/index.html?mode=" + mode;
  webkit_web_view_load_uri(WEBKIT_WEB_VIEW(wv), url.c_str());
  gtk_widget_show_all(win);
  gtk_main();
  return 0;
}
