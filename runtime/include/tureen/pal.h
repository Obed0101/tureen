/* Tureen platform abstraction layer (internal C ABI).
 *
 * One implementation per platform (src/pal/<os>/). The core calls these
 * functions on the main thread only, except tureen_pal_post_main, which any
 * thread may call. See specs/core/ARCHITECTURE.md#platform-abstraction.
 *
 * Every function that a platform cannot provide returns
 * TUREEN_UNSUPPORTED. Nothing silently succeeds.
 */
#ifndef TUREEN_PAL_H
#define TUREEN_PAL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#include "status.h"

typedef struct tureen_window tureen_window;   /* one native window + one WebView */
typedef struct tureen_reply tureen_reply;     /* pending reply to a JS message */
typedef struct tureen_scheme_request tureen_scheme_request;

/* ---- callbacks into the core ------------------------------------------- */

/* A message arrived from the page in `w`. `origin` is the URL of the frame
 * that sent it (scheme://host). The core must call tureen_pal_reply exactly
 * once for `reply`, now or later, unless the window closes first (the PAL
 * then drops pending replies itself). */
typedef void (*tureen_on_message)(void *ctx, tureen_window *w, const char *origin, const uint8_t *msg,
                                  size_t len, tureen_reply *reply);

/* A request for a URL on a registered scheme. The core must call
 * tureen_pal_scheme_finish or tureen_pal_scheme_fail exactly once, now or
 * later. The request stays valid until then or until the window closes;
 * on close the PAL drops pending requests itself, and the core must not
 * touch them after tureen_on_close returns. */
typedef void (*tureen_on_scheme)(void *ctx, tureen_window *w, tureen_scheme_request *req);

/* Navigation started to `url` in the top frame. Return nonzero to allow. */
typedef int (*tureen_on_navigate)(void *ctx, tureen_window *w, const char *url);

/* The window is closing. After this returns, `w` and every pending reply
 * and scheme request of it are invalid. */
typedef void (*tureen_on_close)(void *ctx, tureen_window *w);

/* The top-level page committed a new document (load or reload). Pending
 * calls of the old document must be cancelled. */
typedef void (*tureen_on_document)(void *ctx, tureen_window *w);

typedef void (*tureen_main_fn)(void *arg);

typedef struct tureen_pal_callbacks {
  void *ctx;
  tureen_on_message on_message;
  tureen_on_scheme on_scheme;
  tureen_on_navigate on_navigate;
  tureen_on_close on_close;
  tureen_on_document on_document;
} tureen_pal_callbacks;

typedef struct tureen_window_desc {
  const char *title;      /* UTF-8 */
  int width, height;      /* logical pixels */
  const char *url;        /* initial URL, normally tureen://app/index.html */
  const char *init_js;    /* script injected at document start in every frame */
  size_t init_js_len;
  int devtools;           /* nonzero: allow the inspector (dev runtimes only) */
  void (*initial_load)(int ok); /* update trial: first app-origin load done (ok = 2xx) */
  int hidden;             /* nonzero: create the window hidden; the page still loads */
} tureen_window_desc;

/* ---- lifecycle ---------------------------------------------------------- */

tureen_status tureen_pal_init(const tureen_pal_callbacks *cb);
/* Runs the main loop until tureen_pal_quit. Returns the exit code. */
int tureen_pal_run(void);
void tureen_pal_quit(int code);
/* Any thread: run fn(arg) on the main thread soon. */
tureen_status tureen_pal_post_main(tureen_main_fn fn, void *arg);
/* Main thread: run fn(arg) once after `ms`. Returns 0 on failure. */
uint64_t tureen_pal_timer_start(uint32_t ms, tureen_main_fn fn, void *arg);
void tureen_pal_timer_cancel(uint64_t timer);
int64_t tureen_pal_now_ns(void);

/* ---- windows and WebViews ----------------------------------------------- */

/* The scheme must be registered before the first window. */
tureen_status tureen_pal_scheme_register(const char *scheme);
tureen_status tureen_pal_window_create(const tureen_window_desc *desc, tureen_window **out);
tureen_status tureen_pal_window_close(tureen_window *w);
/* Window properties (Phase 3 `window` module). Sizes are the content area
   in logical pixels. */
tureen_status tureen_pal_window_set_title(tureen_window *w, const char *title);
tureen_status tureen_pal_window_set_size(tureen_window *w, int width, int height);
tureen_status tureen_pal_window_get_size(tureen_window *w, int *width, int *height);
/* Show the window and bring it to the front. */
tureen_status tureen_pal_window_focus(tureen_window *w);
/* Show (nonzero) or hide (zero) the window without destroying it or its
   page. Mobile PALs return TUREEN_UNSUPPORTED. */
tureen_status tureen_pal_window_set_visible(tureen_window *w, int visible);
/* Deliver a message to the page: calls window.__tureen_recv(<json>). */
tureen_status tureen_pal_webview_post(tureen_window *w, const uint8_t *json, size_t len);
tureen_status tureen_pal_webview_eval(tureen_window *w, const char *js, size_t len);
tureen_status tureen_pal_reply(tureen_reply *reply, const uint8_t *json, size_t len);

/* Dev runtimes (Phase 4): PNG image of the visible WebView content. On
 * TUREEN_OK the PAL calls `done` exactly once on the main thread, with
 * status TUREEN_OK and the PNG bytes (valid only during the call), or with
 * an error status and no bytes, also when the window closes first. */
typedef void (*tureen_snapshot_done)(void *ctx, tureen_status status, const uint8_t *png, size_t len);
tureen_status tureen_pal_window_snapshot(tureen_window *w, tureen_snapshot_done done, void *ctx);

/* Name and version of the system WebView, such as "WebKitGTK 2.48.1".
   Static storage; callable before tureen_pal_init. */
const char *tureen_pal_webview_version(void);

/* ---- custom scheme requests --------------------------------------------- */

const char *tureen_pal_scheme_url(tureen_scheme_request *req);
const char *tureen_pal_scheme_method(tureen_scheme_request *req);
/* Request body. Returns TUREEN_UNSUPPORTED if the engine does not expose
 * bodies for this request. The bytes stay valid until the request ends. */
tureen_status tureen_pal_scheme_body(tureen_scheme_request *req, const uint8_t **data, size_t *len);
/* Response. `data` is copied. `headers` is NULL or "Name: value\n" lines. */
tureen_status tureen_pal_scheme_finish(tureen_scheme_request *req, int status, const char *mime,
                                       const char *headers, const uint8_t *data, size_t len);
/* Error response with a text/plain body holding `reason`. */
tureen_status tureen_pal_scheme_fail(tureen_scheme_request *req, int status, const char *reason);

#ifdef __cplusplus
}
#endif

#endif /* TUREEN_PAL_H */
