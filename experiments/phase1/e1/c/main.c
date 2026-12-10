// E1 size/behavior floor: plain C on the WebKitGTK 4.1 C API.
// Same behavior as the Zig and Rust prototypes. Not production code.
#include <webkit2/webkit2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "index_html.h" /* generated: index_html[], index_html_len */

static int ram_mode = 0;

static void print_ts(const char *tag) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  printf("%s %lld\n", tag, (long long)t.tv_sec * 1000000000LL + t.tv_nsec);
  fflush(stdout);
}

static void on_scheme(WebKitURISchemeRequest *req, gpointer data) {
  (void)data;
  GInputStream *s = g_memory_input_stream_new_from_data(index_html, index_html_len, NULL);
  webkit_uri_scheme_request_finish(req, s, index_html_len, "text/html");
  g_object_unref(s);
}

static gboolean on_msg(WebKitUserContentManager *m, JSCValue *v,
                       WebKitScriptMessageReply *reply, gpointer data) {
  (void)m; (void)data;
  char *s = jsc_value_to_string(v);
  int quit = 0;
  if (strcmp(s, "ready") == 0) print_ts("READY");
  else if (strncmp(s, "result:", 7) == 0) { printf("RESULT %s\n", s + 7); fflush(stdout); }
  else if (strcmp(s, "done") == 0) quit = !ram_mode;
  JSCValue *r = jsc_value_new_string(jsc_value_get_context(v), "ok");
  webkit_script_message_reply_return_value(reply, r);
  g_object_unref(r);
  g_free(s);
  if (quit) gtk_main_quit();
  return TRUE;
}

int main(int argc, char **argv) {
  gtk_init(&argc, &argv);
  const char *mode = getenv("TUREEN_BENCH");
  if (!mode) mode = "startup";
  ram_mode = strcmp(mode, "ram") == 0;

  webkit_web_context_register_uri_scheme(webkit_web_context_get_default(), "tureen", on_scheme, NULL, NULL);
  WebKitUserContentManager *ucm = webkit_user_content_manager_new();
  g_signal_connect(ucm, "script-message-with-reply-received::tureen", G_CALLBACK(on_msg), NULL);
  webkit_user_content_manager_register_script_message_handler_with_reply(ucm, "tureen", NULL);

  GtkWidget *win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  gtk_window_set_default_size(GTK_WINDOW(win), 800, 600);
  GtkWidget *wv = webkit_web_view_new_with_user_content_manager(ucm);
  gtk_container_add(GTK_CONTAINER(win), wv);
  g_signal_connect(win, "destroy", G_CALLBACK(gtk_main_quit), NULL);

  char url[64];
  snprintf(url, sizeof url, "tureen://app/index.html?mode=%s", mode);
  webkit_web_view_load_uri(WEBKIT_WEB_VIEW(wv), url);
  gtk_widget_show_all(win);
  gtk_main();
  return 0;
}
