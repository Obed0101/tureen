/* E6 host: WebKitGTK window serving page.html (TUREEN_PAGE) from tureen://.
 * Handlers "json", "cbor", "raw" decode the message natively (yyjson,
 * tinycbor well-formedness + UTF-8 validation, or byte access) and reply "ok"; "ctl" receives
 * result/done. The same decoders also serve POST bodies on tureen://app/ipc/<fmt>.
 * Native decode time and the JS value kind received are printed per phase. */
#include <webkit2/webkit2.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "yyjson.h"
#include "cbor.h"

static gchar *page; static gsize page_len;
static double ns_total[3]; static long count[3]; static long fail[3]; static const char *kind[3];

static double now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e9 + t.tv_nsec; }

static const guint8 *bytes_of(JSCValue *v, gsize *len) {
  if (jsc_value_is_typed_array(v)) return jsc_value_typed_array_get_data(v, len);
  if (jsc_value_is_array_buffer(v)) return jsc_value_array_buffer_get_data(v, len);
  *len = 0; return NULL;
}

static const char *kind_of(JSCValue *v) {
  if (jsc_value_is_typed_array(v)) return "typed_array";
  if (jsc_value_is_array_buffer(v)) return "array_buffer";
  if (jsc_value_is_string(v)) return "string";
  if (jsc_value_is_array(v)) return "array";
  if (jsc_value_is_object(v)) return "object";
  return "other";
}

static void reply_ok(JSCValue *v, WebKitScriptMessageReply *reply) {
  JSCValue *r = jsc_value_new_string(jsc_value_get_context(v), "ok");
  webkit_script_message_reply_return_value(reply, r);
  g_object_unref(r);
}

/* k: 0 json (yyjson), 1 cbor (tinycbor), 2 raw bytes. Returns 1 on success. */
static int decode_buf(int k, const guint8 *b, gsize n) {
  if (k == 0) {
    yyjson_doc *doc = yyjson_read((const char *)b, n, 0);
    int ok = doc != NULL; yyjson_doc_free(doc); return ok;
  }
  if (k == 1) {
    CborParser p; CborValue it;
    return cbor_parser_init(b, n, 0, &p, &it) == CborNoError &&
           cbor_value_validate(&it, CborValidateUtf8 | CborValidateCompleteData) == CborNoError;
  }
  if (n == 0) return 0;
  volatile guint8 x = b[n - 1]; (void)x; return 1;
}

static gboolean on_fmt(WebKitUserContentManager *m, JSCValue *v, WebKitScriptMessageReply *reply, gpointer d) {
  (void)m;
  int k = GPOINTER_TO_INT(d), ok = 0;
  if (!count[k]) kind[k] = kind_of(v);
  double t0 = now_ns();
  if (k == 0) {
    char *str = jsc_value_to_string(v);
    ok = decode_buf(0, (const guint8 *)str, strlen(str));
    g_free(str);
  } else {
    gsize n; const guint8 *b = bytes_of(v, &n);
    ok = b && decode_buf(k, b, n);
  }
  ns_total[k] += now_ns() - t0; count[k]++; if (!ok) fail[k]++;
  reply_ok(v, reply);
  return TRUE;
}

static char phase[64];

static void flush_phase(void) {
  for (int k = 0; k < 3; k++) {
    if (count[k])
      printf("NATIVE {\"phase\": \"%s\", \"kind\": \"%s\", \"calls\": %ld, \"failed\": %ld, \"mean_decode_us\": %.3f}\n",
             phase, kind[k] ? kind[k] : "", count[k], fail[k], ns_total[k] / count[k] / 1e3);
    ns_total[k] = 0; count[k] = 0; fail[k] = 0; kind[k] = NULL;
  }
  fflush(stdout);
}

static gboolean on_ctl(WebKitUserContentManager *m, JSCValue *v, WebKitScriptMessageReply *reply, gpointer d) {
  (void)m; (void)d;
  char *s = jsc_value_to_string(v);
  int quit = strcmp(s, "done") == 0;
  if (strncmp(s, "phase:", 6) == 0) { flush_phase(); g_strlcpy(phase, s + 6, sizeof phase); }
  else if (strncmp(s, "result:", 7) == 0) { printf("RESULT %s\n", s + 7); fflush(stdout); }
  g_free(s);
  reply_ok(v, reply);
  if (quit) { flush_phase(); gtk_main_quit(); }
  return TRUE;
}

static void finish_text(WebKitURISchemeRequest *req, const char *text) {
  GInputStream *s = g_memory_input_stream_new_from_data(g_strdup(text), strlen(text), g_free);
  webkit_uri_scheme_request_finish(req, s, strlen(text), "text/plain");
  g_object_unref(s);
}

/* tureen://app/page.html serves the page; POST tureen://app/ipc/<fmt> reads
 * the request body, decodes it natively and answers "ok". */
static void on_scheme(WebKitURISchemeRequest *req, gpointer data) {
  (void)data;
  const char *path = webkit_uri_scheme_request_get_path(req);
  if (g_str_has_prefix(path, "/ipc/")) {
    const char *f = path + 5;
    int k = strcmp(f, "json") == 0 ? 0 : strcmp(f, "cbor") == 0 ? 1 : 2;
    if (!count[k]) kind[k] = "http_body";
    GByteArray *buf = g_byte_array_new();
    GInputStream *body = webkit_uri_scheme_request_get_http_body(req);
    if (body) {
      guint8 chunk[65536]; gssize r;
      while ((r = g_input_stream_read(body, chunk, sizeof chunk, NULL, NULL)) > 0) g_byte_array_append(buf, chunk, r);
      g_object_unref(body);
    }
    double t0 = now_ns();
    int ok = buf->len && decode_buf(k, buf->data, buf->len);
    ns_total[k] += now_ns() - t0; count[k]++; if (!ok) fail[k]++;
    g_byte_array_unref(buf);
    finish_text(req, "ok");
    return;
  }
  GInputStream *s = g_memory_input_stream_new_from_data(page, page_len, NULL);
  webkit_uri_scheme_request_finish(req, s, page_len, "text/html");
  g_object_unref(s);
}

int main(int argc, char **argv) {
  gtk_init(&argc, &argv);
  if (!g_file_get_contents(getenv("TUREEN_PAGE"), &page, &page_len, NULL)) return 2;
  WebKitWebContext *ctx = webkit_web_context_get_default();
  webkit_web_context_register_uri_scheme(ctx, "tureen", on_scheme, NULL, NULL);
  WebKitSecurityManager *sm = webkit_web_context_get_security_manager(ctx);
  webkit_security_manager_register_uri_scheme_as_secure(sm, "tureen");
  webkit_security_manager_register_uri_scheme_as_cors_enabled(sm, "tureen");
  WebKitUserContentManager *ucm = webkit_user_content_manager_new();
  const char *fmts[] = {"json", "cbor", "raw"};
  for (int k = 0; k < 3; k++) {
    char sig[96]; snprintf(sig, sizeof sig, "script-message-with-reply-received::%s", fmts[k]);
    g_signal_connect(ucm, sig, G_CALLBACK(on_fmt), GINT_TO_POINTER(k));
    webkit_user_content_manager_register_script_message_handler_with_reply(ucm, fmts[k], NULL);
  }
  g_signal_connect(ucm, "script-message-with-reply-received::ctl", G_CALLBACK(on_ctl), NULL);
  webkit_user_content_manager_register_script_message_handler_with_reply(ucm, "ctl", NULL);
  GtkWidget *win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  GtkWidget *wv = webkit_web_view_new_with_user_content_manager(ucm);
  gtk_container_add(GTK_CONTAINER(win), wv);
  webkit_web_view_load_uri(WEBKIT_WEB_VIEW(wv), "tureen://app/page.html");
  gtk_widget_show_all(win);
  gtk_main();
  return 0;
}
