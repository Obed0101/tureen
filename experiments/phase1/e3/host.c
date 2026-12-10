/* E3 host (Linux, WebKitGTK): call lifecycle on the message channel.
 * Calls, cancellation, in-flight limits, window close and navigation with
 * calls in flight, and a credit-limited byte stream over the custom scheme.
 *
 * Message handler "ipc" (with reply), one string per message:
 *   "c <id> <op> <ms> <arg>"  call; the reply is "1<value>" or "0<ERROR_CODE>"
 *   "x <id>"                  cancel; JS has already rejected the promise
 * ops: echo (immediate), sleep (main-loop timer, ms), spin (worker thread,
 * busy for ms, checks its cancellation flag every millisecond).
 * Handler "ctl" (with reply): test control and counters.
 * Scheme: tureen://app/page.html, tureen://app/s?sid=&seq=&ack=&c=&w=&n=
 * (chunk <seq> of stream <sid>; allowed only if seq < ack + w).
 * Throwaway experiment code. */
#include <webkit2/webkit2.h>
#include <libsoup/soup.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <dirent.h>

enum { OP_ECHO, OP_SLEEP, OP_SPIN };

typedef struct Win Win;
typedef struct {
  gint refs;
  gint64 id;
  Win *w;
  guint gen;
  gint cancelled;
  int op, ms;
  guint timer;
  WebKitScriptMessageReply *reply;
  JSCContext *ctx;
  char arg[40];
} Call;

typedef struct {
  Win *w;
  gint64 sid;
  gsize chunk, window, nchunks;
  gint64 acked, produced, max_ahead;
  GList *jobs;                      /* chunk requests not answered yet */
} Stream;

typedef struct {
  Stream *s;                        /* NULL once the stream is gone */
  WebKitURISchemeRequest *req;
  gint64 seq;
  guint8 *data;
} Job;

struct Win {
  gint refs;
  int idx;
  gboolean alive;
  guint gen;
  GtkWidget *window;
  WebKitWebView *view;
  WebKitUserContentManager *ucm;
  GHashTable *calls;                /* id -> Call* (one reference) */
  GHashTable *streams;              /* sid -> Stream* */
  guint limit;
  gint64 last_sid;                  /* streams are created once, in sid order */
};

/* ---- counters ------------------------------------------------------------ */
static gint calls_alive, windows_alive, streams_alive, jobs_alive;
static gint observed_cancel;        /* spin workers that saw the flag */
static gint64 dropped_late, cancelled_by_js, cancelled_on_close, cancelled_on_nav;
static gint64 limit_rejects, dup_rejects, unknown_rejects, credit_violations;
static gint64 chunks_dropped_closed, max_inflight;
static GThreadPool *pool;
static gchar *page; static gsize page_len;
static int cycles_total, cycle_no;
static GString *cycle_log;
static Win *main_win;

static gint64 now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (gint64)t.tv_sec * 1000000000 + t.tv_nsec; }

/* RTT probe: arrival times of consecutive echo calls (native clock). */
static gint64 *rtt; static int rtt_n, rtt_cap;

static long rss_kb(void) {
  long pages = 0, res = 0;
  FILE *f = fopen("/proc/self/statm", "r");
  if (f) { if (fscanf(f, "%ld %ld", &pages, &res) != 2) res = 0; fclose(f); }
  return res * (sysconf(_SC_PAGESIZE) / 1024);
}

static int child_processes(void) {
  int n = 0; pid_t me = getpid();
  DIR *d = opendir("/proc");
  struct dirent *e;
  while (d && (e = readdir(d))) {
    if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
    char p[300], buf[512]; snprintf(p, sizeof p, "/proc/%s/stat", e->d_name);
    FILE *f = fopen(p, "r");
    if (!f) continue;
    if (fgets(buf, sizeof buf, f)) {
      char *r = strrchr(buf, ')'); int ppid = 0;
      if (r && sscanf(r + 2, "%*c %d", &ppid) == 1 && ppid == me) n++;
    }
    fclose(f);
  }
  if (d) closedir(d);
  return n;
}

/* ---- objects ------------------------------------------------------------- */
static Win *win_ref(Win *w) { g_atomic_int_inc(&w->refs); return w; }
static void win_unref(Win *w) {
  if (!g_atomic_int_dec_and_test(&w->refs)) return;
  g_hash_table_destroy(w->calls);
  g_hash_table_destroy(w->streams);
  g_free(w);
  g_atomic_int_add(&windows_alive, -1);
}

static Call *call_ref(Call *c) { g_atomic_int_inc(&c->refs); return c; }
static void call_unref(Call *c) {
  if (!g_atomic_int_dec_and_test(&c->refs)) return;
  if (c->reply) webkit_script_message_reply_unref(c->reply);
  if (c->ctx) g_object_unref(c->ctx);
  win_unref(c->w);
  g_free(c);
  g_atomic_int_add(&calls_alive, -1);
}

static void reply_str(WebKitScriptMessageReply *reply, JSCContext *ctx, const char *s) {
  JSCValue *v = jsc_value_new_string(ctx, s);
  webkit_script_message_reply_return_value(reply, v);
  g_object_unref(v);
}

/* Settle a call that is still registered: reply and drop the table reference. */
static void settle(Call *c, gboolean ok, const char *val) {
  char out[64]; g_snprintf(out, sizeof out, "%c%s", ok ? '1' : '0', val);
  reply_str(c->reply, c->ctx, out);
  webkit_script_message_reply_unref(c->reply); c->reply = NULL;
  g_hash_table_steal(c->w->calls, &c->id);
  call_unref(c);
}

/* Cancel a registered call: no reply (JS settled it, or the page is gone). */
static void cancel_call(Call *c) {
  g_atomic_int_set(&c->cancelled, 1);
  if (c->timer) { g_source_remove(c->timer); c->timer = 0; call_unref(c); }
  g_hash_table_steal(c->w->calls, &c->id);
  call_unref(c);
}

/* Completion on the main thread, for timers and workers. */
static void complete(Call *c) {
  Call *cur = c->w->alive ? g_hash_table_lookup(c->w->calls, &c->id) : NULL;
  if (g_atomic_int_get(&c->cancelled) || cur != c || c->gen != c->w->gen) { dropped_late++; return; }
  settle(c, TRUE, c->arg);
}

static gboolean sleep_done(gpointer p) {
  Call *c = p;
  c->timer = 0;
  complete(c);
  call_unref(c);                     /* the timer's reference */
  return G_SOURCE_REMOVE;
}

static gboolean spin_done(gpointer p) { Call *c = p; complete(c); call_unref(c); return G_SOURCE_REMOVE; }

/* ---- streams --------------------------------------------------------------- */
static void job_free(Job *j) {
  g_object_unref(j->req);
  g_free(j->data);
  g_free(j);
  g_atomic_int_add(&jobs_alive, -1);
}

static void stream_free(Stream *s) {
  /* Answer chunk requests still waiting, then forget them; workers that still
   * hold a job see s == NULL and drop it. */
  for (GList *l = s->jobs; l; l = l->next) {
    Job *j = l->data;
    if (s->w->alive) {
      GError *e = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_CANCELLED, "stream closed");
      webkit_uri_scheme_request_finish_error(j->req, e);
      g_error_free(e);
    }
    j->s = NULL;
  }
  g_list_free(s->jobs);
  g_free(s);
  g_atomic_int_add(&streams_alive, -1);
}

static void close_streams(Win *w) {
  GHashTableIter it; gpointer k, v;
  g_hash_table_iter_init(&it, w->streams);
  while (g_hash_table_iter_next(&it, &k, &v)) { stream_free(v); g_hash_table_iter_remove(&it); }
}

static gboolean chunk_ready(gpointer p) {
  Job *j = p;
  Stream *s = j->s;
  if (!s || !s->w->alive) { chunks_dropped_closed++; job_free(j); return G_SOURCE_REMOVE; }
  s->jobs = g_list_remove(s->jobs, j);
  GInputStream *in = g_memory_input_stream_new_from_data(j->data, s->chunk, g_free);
  j->data = NULL;
  WebKitURISchemeResponse *r = webkit_uri_scheme_response_new(in, (gint64)s->chunk);
  webkit_uri_scheme_response_set_content_type(r, "application/octet-stream");
  webkit_uri_scheme_request_finish_with_response(j->req, r);
  g_object_unref(r); g_object_unref(in);
  gboolean last = j->seq + 1 == (gint64)s->nchunks;
  job_free(j);
  if (last) { g_hash_table_remove(s->w->streams, &s->sid); stream_free(s); }
  return G_SOURCE_REMOVE;
}

/* ---- worker pool ------------------------------------------------------------ */
typedef struct { int kind; gpointer p; } Work;

static void worker(gpointer data, gpointer unused) {
  (void)unused;
  Work *wk = data;
  if (wk->kind == 0) {
    Call *c = wk->p;
    for (int i = 0; i < c->ms; i++) {
      if (g_atomic_int_get(&c->cancelled)) { g_atomic_int_inc(&observed_cancel); break; }
      gint64 end = now_ns() + 1000000;
      while (now_ns() < end) { }        /* busy: stands for blocking work */
    }
    g_main_context_invoke(NULL, spin_done, c);
  } else {
    Job *j = wk->p;
    /* Produce the chunk: pattern bytes tagged with the sequence number. */
    gsize n = 0;
    Stream *s = j->s;
    if (s) n = s->chunk;
    j->data = g_malloc(n ? n : 1);
    for (gsize i = 0; i < n; i++) j->data[i] = (guint8)((i * 31 + (gsize)j->seq) & 255);
    g_main_context_invoke(NULL, chunk_ready, j);
  }
  g_free(wk);
}

static void push_work(int kind, gpointer p) {
  Work *wk = g_new(Work, 1); wk->kind = kind; wk->p = p;
  g_thread_pool_push(pool, wk, NULL);
}

/* ---- scheme ------------------------------------------------------------------ */
static gint64 qnum(const char *uri, const char *key, gint64 def) {
  const char *q = strchr(uri, '?');
  if (!q) return def;
  gchar **parts = g_strsplit(q + 1, "&", -1);
  gint64 v = def; size_t kl = strlen(key);
  for (gchar **p = parts; *p; p++)
    if (strncmp(*p, key, kl) == 0 && (*p)[kl] == '=') v = g_ascii_strtoll(*p + kl + 1, NULL, 10);
  g_strfreev(parts);
  return v;
}

static void fail(WebKitURISchemeRequest *req, const char *msg) {
  GError *e = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_FAILED, msg);
  webkit_uri_scheme_request_finish_error(req, e);
  g_error_free(e);
}

static void on_scheme(WebKitURISchemeRequest *req, gpointer data) {
  (void)data;
  const char *path = webkit_uri_scheme_request_get_path(req);
  const char *uri = webkit_uri_scheme_request_get_uri(req);
  WebKitWebView *view = webkit_uri_scheme_request_get_web_view(req);
  Win *w = view ? g_object_get_data(G_OBJECT(view), "win") : NULL;
  if (strcmp(path, "/s") == 0 && w && w->alive) {
    gint64 sid = qnum(uri, "sid", 0), seq = qnum(uri, "seq", 0), ack = qnum(uri, "ack", 0);
    Stream *s = g_hash_table_lookup(w->streams, &sid);
    if (!s && sid > w->last_sid) {
      w->last_sid = sid;
      s = g_new0(Stream, 1);
      s->w = w; s->sid = sid;
      s->chunk = (gsize)qnum(uri, "c", 65536); s->window = (gsize)qnum(uri, "w", 4); s->nchunks = (gsize)qnum(uri, "n", 1);
      g_hash_table_insert(w->streams, &s->sid, s);
      g_atomic_int_inc(&streams_alive);
    }
    if (!s) { fail(req, "no such stream"); return; }
    if (ack > s->acked) s->acked = ack;
    if (seq >= s->acked + (gint64)s->window || seq >= (gint64)s->nchunks) { credit_violations++; fail(req, "E_LIMIT credit"); return; }
    s->produced++;
    if (s->produced - s->acked > s->max_ahead) s->max_ahead = s->produced - s->acked;
    Job *j = g_new0(Job, 1);
    j->s = s; j->req = g_object_ref(req); j->seq = seq;
    s->jobs = g_list_prepend(s->jobs, j);
    g_atomic_int_inc(&jobs_alive);
    push_work(1, j);
    return;
  }
  GInputStream *in = g_memory_input_stream_new_from_data(page, page_len, NULL);
  WebKitURISchemeResponse *r = webkit_uri_scheme_response_new(in, page_len);
  webkit_uri_scheme_response_set_content_type(r, "text/html");
  webkit_uri_scheme_request_finish_with_response(req, r);
  g_object_unref(r); g_object_unref(in);
}

/* ---- messages --------------------------------------------------------------- */
static void reject_now(WebKitScriptMessageReply *reply, JSCContext *ctx, const char *code) {
  char out[64]; g_snprintf(out, sizeof out, "0%s", code);
  reply_str(reply, ctx, out);
}

static gboolean on_ipc(WebKitUserContentManager *m, JSCValue *v, WebKitScriptMessageReply *reply, gpointer d) {
  (void)m;
  Win *w = d;
  JSCContext *ctx = jsc_value_get_context(v);
  char *s = jsc_value_to_string(v);
  gint64 id = 0; int ms = 0; char op[16] = "", arg[40] = "";
  if (s[0] == 'x' && sscanf(s, "x %" G_GINT64_FORMAT, &id) == 1) {
    Call *c = g_hash_table_lookup(w->calls, &id);
    if (c) { cancelled_by_js++; cancel_call(c); }
    reply_str(reply, ctx, "1");
  } else if (s[0] == 'c' && sscanf(s, "c %" G_GINT64_FORMAT " %15s %d %39s", &id, op, &ms, arg) == 4) {
    if (rtt && rtt_n < rtt_cap) rtt[rtt_n++] = now_ns();
    int o = !strcmp(op, "echo") ? OP_ECHO : !strcmp(op, "sleep") ? OP_SLEEP : !strcmp(op, "spin") ? OP_SPIN : -1;
    if (o < 0) { unknown_rejects++; reject_now(reply, ctx, "E_UNSUPPORTED"); }
    else if (g_hash_table_contains(w->calls, &id)) { dup_rejects++; reject_now(reply, ctx, "E_INVALID_ARGUMENT"); }
    else if (o == OP_ECHO) { char out[48]; g_snprintf(out, sizeof out, "1%s", arg); reply_str(reply, ctx, out); }
    else if (g_hash_table_size(w->calls) >= w->limit) { limit_rejects++; reject_now(reply, ctx, "E_LIMIT"); }
    else {
      Call *c = g_new0(Call, 1);
      c->refs = 1; c->id = id; c->w = win_ref(w); c->gen = w->gen; c->op = o; c->ms = ms;
      c->reply = webkit_script_message_reply_ref(reply); c->ctx = g_object_ref(ctx);
      g_strlcpy(c->arg, arg, sizeof c->arg);
      g_atomic_int_inc(&calls_alive);
      g_hash_table_insert(w->calls, &c->id, c);
      if ((gint64)g_hash_table_size(w->calls) > max_inflight) max_inflight = g_hash_table_size(w->calls);
      if (o == OP_SLEEP) c->timer = g_timeout_add(ms, sleep_done, call_ref(c));
      else push_work(0, call_ref(c));
    }
  } else {
    reject_now(reply, ctx, "E_INVALID_ARGUMENT");
  }
  g_free(s);
  return TRUE;
}

static void cancel_all(Win *w, gint64 *counter) {
  GList *all = g_hash_table_get_values(w->calls);
  for (GList *l = all; l; l = l->next) { (*counter)++; cancel_call(l->data); }
  g_list_free(all);
  close_streams(w);
}

static void open_window(int idx, const char *mode);

static gboolean close_window(gpointer p) {
  Win *w = p;
  if (!w->alive) { win_unref(w); return G_SOURCE_REMOVE; }
  cancel_all(w, &cancelled_on_close);
  w->alive = FALSE;
  g_signal_handlers_disconnect_by_data(w->ucm, w);
  gtk_widget_destroy(w->window);
  w->window = NULL; w->view = NULL; w->ucm = NULL;
  if (w == main_win) main_win = NULL;
  win_unref(w);                       /* the reference of this idle callback */
  win_unref(w);                       /* the window's own reference */
  return G_SOURCE_REMOVE;
}

static gboolean next_cycle(gpointer p) {
  (void)p;
  if (cycle_no < cycles_total) {
    cycle_no++;
    g_string_append_printf(cycle_log, "%s{\"cycle\":%d,\"rss_kb\":%ld,\"children\":%d,\"calls_alive\":%d,\"windows_alive\":%d,\"streams_alive\":%d,\"jobs_alive\":%d}",
                           cycle_log->len > 1 ? "," : "", cycle_no, rss_kb(), child_processes(),
                           g_atomic_int_get(&calls_alive), g_atomic_int_get(&windows_alive),
                           g_atomic_int_get(&streams_alive), g_atomic_int_get(&jobs_alive));
    open_window(cycle_no, "cycle");
  } else {
    gtk_main_quit();
  }
  return G_SOURCE_REMOVE;
}

static void stats_json(GString *o) {
  g_string_append_printf(o, "{\"calls_alive\":%d,\"windows_alive\":%d,\"streams_alive\":%d,\"jobs_alive\":%d,"
    "\"observed_cancel\":%d,\"dropped_late\":%" G_GINT64_FORMAT ",\"cancelled_by_js\":%" G_GINT64_FORMAT ","
    "\"cancelled_on_close\":%" G_GINT64_FORMAT ",\"cancelled_on_nav\":%" G_GINT64_FORMAT ",\"limit_rejects\":%" G_GINT64_FORMAT ","
    "\"dup_rejects\":%" G_GINT64_FORMAT ",\"unknown_rejects\":%" G_GINT64_FORMAT ",\"credit_violations\":%" G_GINT64_FORMAT ","
    "\"chunks_dropped_closed\":%" G_GINT64_FORMAT ",\"max_inflight\":%" G_GINT64_FORMAT ",\"rss_kb\":%ld}",
    g_atomic_int_get(&calls_alive), g_atomic_int_get(&windows_alive), g_atomic_int_get(&streams_alive),
    g_atomic_int_get(&jobs_alive), g_atomic_int_get(&observed_cancel), dropped_late, cancelled_by_js,
    cancelled_on_close, cancelled_on_nav, limit_rejects, dup_rejects, unknown_rejects, credit_violations,
    chunks_dropped_closed, max_inflight, rss_kb());
}

static int cmp64(const void *a, const void *b) { gint64 x = *(const gint64 *)a, y = *(const gint64 *)b; return x < y ? -1 : x > y; }

static gboolean on_ctl(WebKitUserContentManager *m, JSCValue *v, WebKitScriptMessageReply *reply, gpointer d) {
  (void)m;
  Win *w = d;
  JSCContext *ctx = jsc_value_get_context(v);
  char *s = jsc_value_to_string(v);
  GString *out = g_string_new("ok");
  if (!strncmp(s, "limit ", 6)) { w->limit = (guint)atoi(s + 6); max_inflight = 0; }
  else if (!strncmp(s, "rtt ", 4)) { g_free(rtt); rtt_cap = atoi(s + 4); rtt_n = 0; rtt = g_new(gint64, rtt_cap); }
  else if (!strcmp(s, "rtt_get")) {
    /* Interval between consecutive call arrivals = one full round trip. */
    int n = rtt_n - 1;
    gint64 *iv = g_new(gint64, n > 0 ? n : 1);
    for (int i = 0; i < n; i++) iv[i] = rtt[i + 1] - rtt[i];
    qsort(iv, n, sizeof *iv, cmp64);
    double sum = 0; for (int i = 0; i < n; i++) sum += iv[i];
    g_string_printf(out, "{\"n\":%d,\"mean_us\":%.2f,\"p50_us\":%.2f,\"p95_us\":%.2f,\"p99_us\":%.2f,\"max_us\":%.2f}",
                    n, n ? sum / n / 1e3 : 0, n ? iv[n / 2] / 1e3 : 0, n ? iv[(int)(n * 0.95)] / 1e3 : 0,
                    n ? iv[(int)(n * 0.99)] / 1e3 : 0, n ? iv[n - 1] / 1e3 : 0);
    g_free(iv); g_free(rtt); rtt = NULL; rtt_n = rtt_cap = 0;
  }
  else if (!strncmp(s, "produced ", 9)) {
    gint64 sid = g_ascii_strtoll(s + 9, NULL, 10);
    Stream *st = g_hash_table_lookup(w->streams, &sid);
    g_string_printf(out, "{\"produced\":%" G_GINT64_FORMAT ",\"acked\":%" G_GINT64_FORMAT ",\"max_ahead\":%" G_GINT64_FORMAT "}",
                    st ? st->produced : -1, st ? st->acked : -1, st ? st->max_ahead : -1);
  }
  else if (!strncmp(s, "scancel ", 8)) {
    gint64 sid = g_ascii_strtoll(s + 8, NULL, 10);
    Stream *st = g_hash_table_lookup(w->streams, &sid);
    if (st) { g_hash_table_remove(w->streams, &sid); stream_free(st); }
  }
  else if (!strcmp(s, "stats")) { g_string_truncate(out, 0); stats_json(out); }
  else if (!strncmp(s, "result:", 7)) { printf("RESULT %s\n", s + 7); }
  else if (!strcmp(s, "close")) { g_idle_add(close_window, win_ref(w)); }
  else if (!strcmp(s, "next")) { g_idle_add(close_window, win_ref(w)); g_timeout_add(300, next_cycle, NULL); }
  fflush(stdout);
  reply_str(reply, ctx, out->str);
  g_string_free(out, TRUE);
  g_free(s);
  return TRUE;
}

/* Navigation (or reload) cancels every call of the previous page. */
static void on_load(WebKitWebView *view, WebKitLoadEvent ev, gpointer d) {
  (void)view;
  Win *w = d;
  if (ev != WEBKIT_LOAD_STARTED) return;
  w->gen++;
  if (w->gen > 1) { cancel_all(w, &cancelled_on_nav); w->last_sid = 0; }
}

static void open_window(int idx, const char *mode) {
  Win *w = g_new0(Win, 1);
  w->refs = 1; w->idx = idx; w->alive = TRUE; w->limit = 1024;
  w->calls = g_hash_table_new(g_int64_hash, g_int64_equal);
  w->streams = g_hash_table_new(g_int64_hash, g_int64_equal);
  g_atomic_int_inc(&windows_alive);
  w->ucm = webkit_user_content_manager_new();
  g_signal_connect(w->ucm, "script-message-with-reply-received::ipc", G_CALLBACK(on_ipc), w);
  g_signal_connect(w->ucm, "script-message-with-reply-received::ctl", G_CALLBACK(on_ctl), w);
  webkit_user_content_manager_register_script_message_handler_with_reply(w->ucm, "ipc", NULL);
  webkit_user_content_manager_register_script_message_handler_with_reply(w->ucm, "ctl", NULL);
  w->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  gtk_window_set_default_size(GTK_WINDOW(w->window), 800, 600);
  w->view = WEBKIT_WEB_VIEW(webkit_web_view_new_with_user_content_manager(w->ucm));
  g_object_unref(w->ucm);             /* the view keeps it */
  g_object_set_data(G_OBJECT(w->view), "win", w);
  g_signal_connect(w->view, "load-changed", G_CALLBACK(on_load), w);
  gtk_container_add(GTK_CONTAINER(w->window), GTK_WIDGET(w->view));
  char uri[96]; g_snprintf(uri, sizeof uri, "tureen://app/page.html?mode=%s&cycle=%d", mode, idx);
  webkit_web_view_load_uri(w->view, uri);
  gtk_widget_show_all(w->window);
  if (idx == 0) main_win = w;
}

static gboolean final_report(gpointer p) {
  (void)p;
  GString *o = g_string_new(NULL);
  stats_json(o);
  printf("FINAL {\"stats\":%s,\"cycles\":%s]}\n", o->str, cycle_log->str);
  fflush(stdout);
  g_string_free(o, TRUE);
  return G_SOURCE_REMOVE;
}

int main(int argc, char **argv) {
  gtk_init(&argc, &argv);
  if (!g_file_get_contents(getenv("TUREEN_PAGE"), &page, &page_len, NULL)) return 2;
  cycles_total = getenv("TUREEN_CYCLES") ? atoi(getenv("TUREEN_CYCLES")) : 20;
  cycle_log = g_string_new("[");
  pool = g_thread_pool_new(worker, NULL, 8, FALSE, NULL);
  WebKitWebContext *wc = webkit_web_context_get_default();
  webkit_web_context_register_uri_scheme(wc, "tureen", on_scheme, NULL, NULL);
  WebKitSecurityManager *sm = webkit_web_context_get_security_manager(wc);
  webkit_security_manager_register_uri_scheme_as_secure(sm, "tureen");
  webkit_security_manager_register_uri_scheme_as_cors_enabled(sm, "tureen");
  open_window(0, "main");
  gtk_main();
  /* Let workers finish and their completions run, then report. */
  g_thread_pool_free(pool, FALSE, TRUE);
  for (int i = 0; i < 100; i++) g_main_context_iteration(NULL, FALSE);
  final_report(NULL);
  g_string_free(cycle_log, TRUE);
  g_free(page);
  return 0;
}
