/* E5 host (Linux, WebKitGTK): byte channel candidates between page and native.
 * tureen://app/page.html  the test page (served with COOP/COEP so the page can
 *                         be cross-origin isolated, for a finer timer)
 * POST /up                request body -> "<bytes> <sum mod 2^32>"
 * GET  /down?n=N          N pattern bytes from memory, known length
 * GET  /stream?n=N&c=C    N pattern bytes produced on demand, C bytes per read,
 *                         unknown length; counts bytes the engine pulled
 * Script messages (with reply): "b64up" base64 string -> "<bytes> <sum>",
 * "b64down" N -> base64 of N pattern bytes, "ctl" phase/pulled/result/done.
 * Pattern byte i is (i*31+7) & 255. Throwaway experiment code. */
#include <webkit2/webkit2.h>
#include <libsoup/soup.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static gchar *page; static gsize page_len;
static guint8 *pattern; static const gsize PATTERN_MAX = 64u << 20;
static gssize pulled;             /* bytes the engine read from the current stream */

static gint64 now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (gint64)t.tv_sec * 1000000000 + t.tv_nsec; }
static guint8 pat(gsize i) { return (guint8)((i * 31 + 7) & 255); }

/* ---- on-demand stream ---------------------------------------------------- */
typedef struct { GInputStream parent; gsize total, pos, chunk; } GenStream;
typedef struct { GInputStreamClass parent_class; } GenStreamClass;
G_DEFINE_TYPE(GenStream, gen_stream, G_TYPE_INPUT_STREAM)

static gssize gen_read(GInputStream *s, void *buf, gsize count, GCancellable *c, GError **e) {
  (void)c; (void)e;
  GenStream *g = (GenStream *)s;
  gsize n = MIN(count, MIN(g->chunk, g->total - g->pos));
  guint8 *b = buf;
  for (gsize i = 0; i < n; i++) b[i] = pat(g->pos + i);
  g->pos += n;
  g_atomic_pointer_add(&pulled, (gssize)n);
  return (gssize)n;
}
static gboolean gen_close(GInputStream *s, GCancellable *c, GError **e) { (void)s; (void)c; (void)e; return TRUE; }
static void gen_stream_class_init(GenStreamClass *k) {
  G_INPUT_STREAM_CLASS(k)->read_fn = gen_read;
  G_INPUT_STREAM_CLASS(k)->close_fn = gen_close;
}
static void gen_stream_init(GenStream *g) { (void)g; }

/* ---- helpers ------------------------------------------------------------- */
static gsize query_num(const char *uri, const char *key, gsize def) {
  const char *q = strchr(uri, '?');
  if (!q) return def;
  gchar **parts = g_strsplit(q + 1, "&", -1);
  gsize v = def, kl = strlen(key);
  for (gchar **p = parts; *p; p++)
    if (strncmp(*p, key, kl) == 0 && (*p)[kl] == '=') v = g_ascii_strtoull(*p + kl + 1, NULL, 10);
  g_strfreev(parts);
  return v;
}

static void finish(WebKitURISchemeRequest *req, GInputStream *s, gint64 len, const char *type, gboolean isolate) {
  WebKitURISchemeResponse *r = webkit_uri_scheme_response_new(s, len);
  webkit_uri_scheme_response_set_content_type(r, type);
  SoupMessageHeaders *h = soup_message_headers_new(SOUP_MESSAGE_HEADERS_RESPONSE);
  if (isolate) {
    soup_message_headers_append(h, "Cross-Origin-Opener-Policy", "same-origin");
    soup_message_headers_append(h, "Cross-Origin-Embedder-Policy", "require-corp");
  }
  soup_message_headers_append(h, "Cross-Origin-Resource-Policy", "same-origin");
  webkit_uri_scheme_response_set_http_headers(r, h); /* takes ownership */
  webkit_uri_scheme_request_finish_with_response(req, r);
  g_object_unref(r);
}

static void finish_text(WebKitURISchemeRequest *req, gchar *text) {
  gsize n = strlen(text);
  GInputStream *s = g_memory_input_stream_new_from_data(text, n, g_free);
  finish(req, s, n, "text/plain", FALSE);
  g_object_unref(s);
}

static gchar *count_and_sum(const guint8 *b, gsize n) {
  guint32 sum = 0;
  for (gsize i = 0; i < n; i++) sum += b[i];
  return g_strdup_printf("%" G_GSIZE_FORMAT " %u", n, sum);
}

/* ---- scheme handler ------------------------------------------------------ */
static void on_scheme(WebKitURISchemeRequest *req, gpointer data) {
  (void)data;
  const char *path = webkit_uri_scheme_request_get_path(req);
  const char *uri = webkit_uri_scheme_request_get_uri(req);
  if (strcmp(path, "/up") == 0) {
    GByteArray *buf = g_byte_array_new();
    GInputStream *body = webkit_uri_scheme_request_get_http_body(req);
    if (body) {
      guint8 chunk[65536]; gssize r;
      while ((r = g_input_stream_read(body, chunk, sizeof chunk, NULL, NULL)) > 0) g_byte_array_append(buf, chunk, r);
      g_object_unref(body);
    }
    finish_text(req, count_and_sum(buf->data, buf->len));
    g_byte_array_unref(buf);
  } else if (strcmp(path, "/down") == 0) {
    gsize n = MIN(query_num(uri, "n", 0), PATTERN_MAX);
    GInputStream *s = g_memory_input_stream_new_from_data(pattern, n, NULL);
    finish(req, s, n, "application/octet-stream", FALSE);
    g_object_unref(s);
  } else if (strcmp(path, "/stream") == 0) {
    GenStream *g = g_object_new(gen_stream_get_type(), NULL);
    g->total = query_num(uri, "n", 0);
    g->chunk = MAX(query_num(uri, "c", 65536), 1);
    g_atomic_pointer_set(&pulled, 0);
    finish(req, G_INPUT_STREAM(g), -1, "application/octet-stream", FALSE);
    g_object_unref(g);
  } else {
    GInputStream *s = g_memory_input_stream_new_from_data(page, page_len, NULL);
    finish(req, s, page_len, "text/html", TRUE);
    g_object_unref(s);
  }
}

/* ---- script messages ----------------------------------------------------- */
static void reply_str(JSCValue *v, WebKitScriptMessageReply *reply, const char *s) {
  JSCValue *r = jsc_value_new_string(jsc_value_get_context(v), s);
  webkit_script_message_reply_return_value(reply, r);
  g_object_unref(r);
}

static gboolean on_b64up(WebKitUserContentManager *m, JSCValue *v, WebKitScriptMessageReply *reply, gpointer d) {
  (void)m; (void)d;
  char *s = jsc_value_to_string(v);
  gsize n; guchar *b = g_base64_decode(s, &n);
  gchar *out = count_and_sum(b, n);
  reply_str(v, reply, out);
  g_free(out); g_free(b); g_free(s);
  return TRUE;
}

static gboolean on_b64down(WebKitUserContentManager *m, JSCValue *v, WebKitScriptMessageReply *reply, gpointer d) {
  (void)m; (void)d;
  gsize n = MIN((gsize)jsc_value_to_double(v), PATTERN_MAX);
  gchar *b = g_base64_encode(pattern, n);
  reply_str(v, reply, b);
  g_free(b);
  return TRUE;
}

static gboolean on_ctl(WebKitUserContentManager *m, JSCValue *v, WebKitScriptMessageReply *reply, gpointer d) {
  (void)m; (void)d;
  char *s = jsc_value_to_string(v);
  int quit = strcmp(s, "done") == 0;
  char out[64] = "ok";
  if (strncmp(s, "phase:", 6) == 0) { printf("PHASE %s %" G_GINT64_FORMAT "\n", s + 6, now_ns()); }
  else if (strcmp(s, "pulled") == 0) { g_snprintf(out, sizeof out, "%" G_GINT64_FORMAT, (gint64)(gssize)g_atomic_pointer_get(&pulled)); }
  else if (strncmp(s, "result:", 7) == 0) { printf("RESULT %s\n", s + 7); }
  fflush(stdout);
  g_free(s);
  reply_str(v, reply, out);
  if (quit) gtk_main_quit();
  return TRUE;
}

int main(int argc, char **argv) {
  gtk_init(&argc, &argv);
  if (!g_file_get_contents(getenv("TUREEN_PAGE"), &page, &page_len, NULL)) return 2;
  pattern = g_malloc(PATTERN_MAX);
  for (gsize i = 0; i < PATTERN_MAX; i++) pattern[i] = pat(i);
  WebKitWebContext *ctx = webkit_web_context_get_default();
  webkit_web_context_register_uri_scheme(ctx, "tureen", on_scheme, NULL, NULL);
  WebKitSecurityManager *sm = webkit_web_context_get_security_manager(ctx);
  webkit_security_manager_register_uri_scheme_as_secure(sm, "tureen");
  webkit_security_manager_register_uri_scheme_as_cors_enabled(sm, "tureen");
  WebKitUserContentManager *ucm = webkit_user_content_manager_new();
  struct { const char *name; GCallback cb; } h[] = {
    {"b64up", G_CALLBACK(on_b64up)}, {"b64down", G_CALLBACK(on_b64down)}, {"ctl", G_CALLBACK(on_ctl)}};
  for (unsigned i = 0; i < G_N_ELEMENTS(h); i++) {
    char sig[96]; g_snprintf(sig, sizeof sig, "script-message-with-reply-received::%s", h[i].name);
    g_signal_connect(ucm, sig, h[i].cb, NULL);
    webkit_user_content_manager_register_script_message_handler_with_reply(ucm, h[i].name, NULL);
  }
  GtkWidget *win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  GtkWidget *wv = webkit_web_view_new_with_user_content_manager(ucm);
  gtk_container_add(GTK_CONTAINER(win), wv);
  webkit_web_view_load_uri(WEBKIT_WEB_VIEW(wv), "tureen://app/page.html");
  gtk_widget_show_all(win);
  gtk_main();
  return 0;
}
