/* Linux implementation of win/tureen_pal.h on the WebKitGTK 4.1 C API, used
 * by the Go prototype through cgo. Not production code. */
#include <webkit2/webkit2.h>
#include <stdio.h>
#include <time.h>
#include "tureen_pal.h"

static const unsigned char *page;
static size_t page_len;
static tureen_on_message on_message;

long long tureen_pal_now_ns(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long long)t.tv_sec * 1000000000LL + t.tv_nsec;
}

static void on_scheme(WebKitURISchemeRequest *req, gpointer data) {
  (void)data;
  GInputStream *s = g_memory_input_stream_new_from_data(page, page_len, NULL);
  webkit_uri_scheme_request_finish(req, s, page_len, "text/html");
  g_object_unref(s);
}

static gboolean on_msg(WebKitUserContentManager *m, JSCValue *v,
                       WebKitScriptMessageReply *reply, gpointer data) {
  (void)m; (void)data;
  char *s = jsc_value_to_string(v);
  int quit = on_message(s);
  JSCValue *r = jsc_value_new_string(jsc_value_get_context(v), "ok");
  webkit_script_message_reply_return_value(reply, r);
  g_object_unref(r);
  g_free(s);
  if (quit) gtk_main_quit();
  return TRUE;
}

int tureen_pal_run(const unsigned char *html, size_t len, const char *mode, tureen_on_message cb) {
  page = html; page_len = len; on_message = cb;
  gtk_init(NULL, NULL);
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
