/* E7 engine check: does WebKitGTK decode a Content-Encoding header on a
 * custom-scheme response? Serves the file in TUREEN_BODY with the header
 * "Content-Encoding: $TUREEN_ENC" (none if unset). The page prints READY only
 * if its script ran, i.e. the engine decoded the body.
 * Exit: 0 = page ran, 1 = timeout (not decoded). */
#include <webkit2/webkit2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static gchar *body; static gsize body_len; static int ok;

static void on_scheme(WebKitURISchemeRequest *req, gpointer data) {
  (void)data;
  GInputStream *s = g_memory_input_stream_new_from_data(body, body_len, NULL);
  WebKitURISchemeResponse *r = webkit_uri_scheme_response_new(s, body_len);
  webkit_uri_scheme_response_set_content_type(r, "text/html");
  const char *enc = getenv("TUREEN_ENC");
  if (enc && *enc) {
    SoupMessageHeaders *h = soup_message_headers_new(SOUP_MESSAGE_HEADERS_RESPONSE);
    soup_message_headers_append(h, "Content-Encoding", enc);
    webkit_uri_scheme_response_set_http_headers(r, h);
  }
  webkit_uri_scheme_request_finish_with_response(req, r);
  g_object_unref(r); g_object_unref(s);
}

static gboolean on_msg(WebKitUserContentManager *m, JSCValue *v, WebKitScriptMessageReply *reply, gpointer d) {
  (void)m; (void)d;
  char *s = jsc_value_to_string(v);
  if (strcmp(s, "ready") == 0) { ok = 1; puts("READY"); fflush(stdout); gtk_main_quit(); }
  JSCValue *r = jsc_value_new_string(jsc_value_get_context(v), "ok");
  webkit_script_message_reply_return_value(reply, r);
  g_object_unref(r); g_free(s);
  return TRUE;
}

static gboolean on_timeout(gpointer d) { (void)d; gtk_main_quit(); return G_SOURCE_REMOVE; }

int main(int argc, char **argv) {
  gtk_init(&argc, &argv);
  if (!g_file_get_contents(getenv("TUREEN_BODY"), &body, &body_len, NULL)) return 2;
  webkit_web_context_register_uri_scheme(webkit_web_context_get_default(), "tureen", on_scheme, NULL, NULL);
  WebKitUserContentManager *ucm = webkit_user_content_manager_new();
  g_signal_connect(ucm, "script-message-with-reply-received::tureen", G_CALLBACK(on_msg), NULL);
  webkit_user_content_manager_register_script_message_handler_with_reply(ucm, "tureen", NULL);
  GtkWidget *win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  GtkWidget *wv = webkit_web_view_new_with_user_content_manager(ucm);
  gtk_container_add(GTK_CONTAINER(win), wv);
  webkit_web_view_load_uri(WEBKIT_WEB_VIEW(wv), "tureen://app/index.html?mode=startup");
  gtk_widget_show_all(win);
  g_timeout_add_seconds(15, on_timeout, NULL);
  gtk_main();
  return ok ? 0 : 1;
}
