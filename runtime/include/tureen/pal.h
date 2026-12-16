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
 * tureen_pal_scheme_finish, tureen_pal_scheme_finish_stream or
 * tureen_pal_scheme_fail exactly once, now or later. The request stays valid
 * until then or until the window closes; on close the PAL drops pending
 * requests itself, and the core must not touch them after tureen_on_close
 * returns. */
typedef void (*tureen_on_scheme)(void *ctx, tureen_window *w, tureen_scheme_request *req);

/* Navigation started to `url` in the top frame. Return nonzero to allow. */
typedef int (*tureen_on_navigate)(void *ctx, tureen_window *w, const char *url);

/* The window is closing. After this returns, `w` and every pending reply
 * and scheme request of it are invalid. */
typedef void (*tureen_on_close)(void *ctx, tureen_window *w);

/* The top-level page committed a new document (load or reload). Pending
 * calls of the old document must be cancelled. */
typedef void (*tureen_on_document)(void *ctx, tureen_window *w);

/* The user asked to close the window: the native close button, the platform
 * close shortcut (Cmd+W) or an equivalent request. Return nonzero to let the
 * close proceed; zero keeps the window open. The core may emit
 * window.close-requested and veto. tureen_pal_window_close is the
 * runtime-decided close and must not ask this callback again.
 * May be NULL: the close is allowed. */
typedef int (*tureen_on_close_request)(void *ctx, tureen_window *w);

/* The platform asked the app to terminate (macOS Cmd+Q or
 * applicationShouldTerminate:). Return nonzero to allow the quit; zero
 * cancels it. When it returns nonzero the core has already called
 * tureen_pal_quit; the platform must not stop its loop before this callback
 * returns. May be NULL: the quit is allowed. */
typedef int (*tureen_on_quit_request)(void *ctx);

/* The window moved or changed its content size (user drag, window manager or
 * a call). The core reads the geometry with the getters below and debounces
 * its state save. May be NULL. */
typedef void (*tureen_on_window_geometry)(void *ctx, tureen_window *w);

typedef void (*tureen_main_fn)(void *arg);

typedef struct tureen_pal_callbacks {
  void *ctx;
  tureen_on_message on_message;
  tureen_on_scheme on_scheme;
  tureen_on_navigate on_navigate;
  tureen_on_close on_close;
  tureen_on_document on_document;
  tureen_on_close_request on_close_request;
  tureen_on_quit_request on_quit_request;
  tureen_on_window_geometry on_window_geometry;
} tureen_pal_callbacks;

/* Window chrome (P5a). The values match tureen.json and window.create. */
typedef enum tureen_title_bar_style {
  TUREEN_TITLE_BAR_VISIBLE = 0,
  TUREEN_TITLE_BAR_HIDDEN = 1,
  TUREEN_TITLE_BAR_OVERLAY = 2
} tureen_title_bar_style;

typedef enum tureen_theme {
  TUREEN_THEME_SYSTEM = 0,
  TUREEN_THEME_LIGHT = 1,
  TUREEN_THEME_DARK = 2
} tureen_theme;

typedef struct tureen_window_desc {
  const char *title;      /* UTF-8 */
  int width, height;      /* logical pixels, content area */
  const char *url;        /* initial URL, normally tureen://app/index.html */
  const char *init_js;    /* script injected at document start in every frame */
  size_t init_js_len;
  int devtools;           /* nonzero: allow the inspector (dev runtimes only) */
  void (*initial_load)(int ok); /* update trial: first app-origin load done (ok = 2xx) */
  int hidden;             /* nonzero: create the window hidden; the page still loads */
  /* Phase 5 (window chrome and state). Optional fields are 0 or NULL. */
  int min_width, min_height;  /* content minimum; 0: no minimum */
  int center;                 /* nonzero: center when has_position is 0 */
  const char *background_color; /* "#RRGGBB" or "#RRGGBBAA"; NULL: default */
  int title_bar_style;        /* tureen_title_bar_style */
  int hidden_title;           /* nonzero: hide the title text */
  int theme;                  /* tureen_theme */
  int prevent_overflow;       /* nonzero: keep a titlebar strip reachable on macOS */
  /* P5c, macOS only. has_traffic_light_position: inset the three standard
     window buttons for a custom title bar; x and y are logical pixels and y
     raises the title-bar container to at least close.height + y (never below
     the native height). Other platforms ignore these fields, as Tauri does. */
  int has_traffic_light_position;
  int traffic_light_x, traffic_light_y;
  int has_position;           /* nonzero: apply x and y before the first show */
  int x, y;                   /* frame top-left, see tureen_pal_window_get_position */
  int maximized;              /* nonzero: maximize before the first show */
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
/* Set the native appearance after creation (tureen_theme). TUREEN_THEME_SYSTEM
   clears an explicit override and follows the OS. macOS sets the window's
   NSAppearance; GTK sets the process-global application dark preference (an
   approximation that also changes prefers-color-scheme for WebKitGTK); Windows
   supports only system and returns TUREEN_UNSUPPORTED for light and dark.
   Mobile PALs return TUREEN_UNSUPPORTED. */
tureen_status tureen_pal_window_set_theme(tureen_window *w, int theme);
/* Frame position in logical pixels: x and y are the top-left corner in a
 * virtual screen space whose origin is the primary screen's top-left and
 * whose y grows downward (the GTK and Windows convention; the Cocoa PAL
 * converts). Sizes and positions are logical (points), not physical pixels.
 * The setters clamp to the visible screen when the window was created with
 * prevent_overflow. Platforms without a window manager position return
 * TUREEN_UNSUPPORTED. */
tureen_status tureen_pal_window_get_position(tureen_window *w, int *x, int *y);
tureen_status tureen_pal_window_set_position(tureen_window *w, int x, int y);
/* Start moving the window with the current mouse drag (P5b). Call it from a
 * mousedown handler. macOS uses NSApp.currentEvent when it is a mouse-down;
 * while a mouse button is held it synthesizes one at the current pointer,
 * because the asynchronous call may arrive after the event queue moved on.
 * With no held button it returns TUREEN_UNSUPPORTED, as do GTK and Windows
 * when their button check fails. The pointer does not need to be on a native
 * title bar. */
tureen_status tureen_pal_window_start_drag(tureen_window *w);
/* Maximized (zoomed) state. Platforms without the concept return
 * TUREEN_UNSUPPORTED. */
tureen_status tureen_pal_window_set_maximized(tureen_window *w, int maximized);
tureen_status tureen_pal_window_get_maximized(tureen_window *w, int *maximized);
/* Fullscreen and decorated state for the window-state file. -1 is not used:
 * a platform that cannot report a value returns TUREEN_UNSUPPORTED and the
 * core omits the field. */
tureen_status tureen_pal_window_get_fullscreen(tureen_window *w, int *fullscreen);
tureen_status tureen_pal_window_get_decorations(tureen_window *w, int *decorations);
/* Visible work area (screen minus menu bar, dock, taskbar) of the screen
 * nearest the rectangle (x, y, width, height), in the same coordinate space
 * as the position getters. Used to clamp a restored geometry and to keep a
 * window on screen. */
tureen_status tureen_pal_screen_work_area(int x, int y, int width, int height, int *area_x, int *area_y,
                                          int *area_width, int *area_height);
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
/* First value of request header `name`, matched case-insensitively. Returns
 * NULL when the header is absent or the engine does not expose request
 * headers. The string stays valid until the request ends. */
const char *tureen_pal_scheme_header(tureen_scheme_request *req, const char *name);
/* Request body. Returns TUREEN_UNSUPPORTED if the engine does not expose
 * bodies for this request. The bytes stay valid until the request ends. */
tureen_status tureen_pal_scheme_body(tureen_scheme_request *req, const uint8_t **data, size_t *len);
/* Response. `data` is copied. `headers` is NULL or "Name: value\n" lines. */
tureen_status tureen_pal_scheme_finish(tureen_scheme_request *req, int status, const char *mime,
                                       const char *headers, const uint8_t *data, size_t len);
/* Reads a chunk of a streamed response at `offset` into `buf` (at most `len`
 * bytes) and returns the bytes read, or 0 on EOF/error. May be called from a
 * non-main thread. */
typedef size_t (*tureen_scheme_read)(void *ctx, uint64_t offset, uint8_t *buf, size_t len);
/* Releases `ctx` once the response is finished, stopped or rejected. */
typedef void (*tureen_scheme_release)(void *ctx);
/* Response whose `length`-byte body is read on demand with `read`. The PAL
 * calls `release(ctx)` exactly once, even when the request is stopped or
 * invalid. Used for file responses above the in-memory cap. */
tureen_status tureen_pal_scheme_finish_stream(tureen_scheme_request *req, int status, const char *mime,
                                              const char *headers, uint64_t length, tureen_scheme_read read,
                                              void *ctx, tureen_scheme_release release);
/* Error response with a text/plain body holding `reason`. */
tureen_status tureen_pal_scheme_fail(tureen_scheme_request *req, int status, const char *reason);

#ifdef __cplusplus
}
#endif

#endif /* TUREEN_PAL_H */
