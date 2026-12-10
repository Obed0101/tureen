/* Tureen platform abstraction layer: standard modules (Phase 6).
 *
 * Desktop services the dialog, clipboard, shell, notification, menu,
 * dragdrop, tray and http modules need. Same rules as pal.h: main thread
 * only, and every function a platform cannot provide returns
 * TUREEN_UNSUPPORTED. Asynchronous functions call `done` exactly once on the
 * main thread, also when the window closes first (with an error status).
 * Strings are UTF-8 and only valid during the call that passes them.
 */
#ifndef TUREEN_PAL_MODULES_H
#define TUREEN_PAL_MODULES_H

#include "tureen/pal.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- callbacks into the core ------------------------------------------- */

typedef struct tureen_pal_module_callbacks {
  void *ctx;
  /* A window menu item or a tray menu item was picked (w is NULL for the tray). */
  void (*on_menu)(void *ctx, tureen_window *w, const char *id);
  /* Files were dropped on a window with drops enabled. Paths are absolute. */
  void (*on_drop)(void *ctx, tureen_window *w, const char *const *paths, size_t count);
  /* The tray icon was activated. */
  void (*on_tray_click)(void *ctx);
  /* A notification shown by tureen_pal_notification_show was clicked. */
  void (*on_notification_click)(void *ctx, uint64_t id);
} tureen_pal_module_callbacks;

/* Any member may be NULL. Callable before or after tureen_pal_init. */
void tureen_pal_set_module_callbacks(const tureen_pal_module_callbacks *cb);

/* ---- dialogs ------------------------------------------------------------ */

typedef struct tureen_file_filter {
  const char *name;
  const char *const *extensions; /* without the dot */
  size_t count;
} tureen_file_filter;

typedef enum tureen_file_dialog_mode {
  TUREEN_DIALOG_OPEN_FILE = 0,
  TUREEN_DIALOG_OPEN_FOLDER = 1,
  TUREEN_DIALOG_SAVE = 2,
} tureen_file_dialog_mode;

typedef struct tureen_file_dialog {
  tureen_file_dialog_mode mode;
  int multiple;
  const char *title;        /* NULL: platform default */
  const char *default_path; /* folder; NULL: platform default */
  const char *default_name; /* save only */
  const tureen_file_filter *filters;
  size_t filter_count;
} tureen_file_dialog;

/* status TUREEN_OK with count 0 means the user cancelled. */
typedef void (*tureen_file_dialog_done)(void *ctx, tureen_status status, const char *const *paths, size_t count);
tureen_status tureen_pal_dialog_file(tureen_window *w, const tureen_file_dialog *d, tureen_file_dialog_done done,
                                     void *ctx);

typedef enum tureen_message_kind { TUREEN_MESSAGE_INFO = 0, TUREEN_MESSAGE_WARNING = 1, TUREEN_MESSAGE_ERROR = 2 } tureen_message_kind;
/* answer: 1 confirmed (OK or Yes), 0 otherwise. */
typedef void (*tureen_message_done)(void *ctx, tureen_status status, int answer);
tureen_status tureen_pal_dialog_message(tureen_window *w, const char *title, const char *message,
                                        tureen_message_kind kind, int confirm, tureen_message_done done, void *ctx);

/* ---- clipboard ---------------------------------------------------------- */

typedef enum tureen_clip_kind { TUREEN_CLIP_TEXT = 0, TUREEN_CLIP_HTML = 1, TUREEN_CLIP_PNG = 2 } tureen_clip_kind;
/* len 0 when the clipboard holds no data of that kind. */
typedef void (*tureen_clip_done)(void *ctx, tureen_status status, const uint8_t *data, size_t len);
tureen_status tureen_pal_clipboard_read(tureen_clip_kind kind, tureen_clip_done done, void *ctx);
/* HTML: `alt_text` is the plain-text alternative (may be NULL). */
tureen_status tureen_pal_clipboard_write(tureen_clip_kind kind, const uint8_t *data, size_t len, const char *alt_text);

/* ---- shell -------------------------------------------------------------- */

/* Opens an absolute URL with the default handler. The caller checked it. */
tureen_status tureen_pal_open_uri(const char *uri);

/* ---- notifications ------------------------------------------------------ */

/* 1 granted, 0 denied, -1 unavailable (no notification service). */
int tureen_pal_notification_state(void);
/* On TUREEN_OK, *id identifies the notification for on_notification_click. */
tureen_status tureen_pal_notification_show(const char *title, const char *body, uint64_t *id);

/* ---- menus -------------------------------------------------------------- */

typedef struct tureen_menu_item {
  const char *id;          /* NULL or "": no click event (submenu parents) */
  const char *label;       /* "-" is a separator */
  int enabled;
  int checked;             /* -1: not a check item; 0 or 1: check item */
  const char *accelerator; /* NULL or "Ctrl+S" style */
  const struct tureen_menu_item *items;
  size_t count;
} tureen_menu_item;

/* count 0 removes the menu bar. */
tureen_status tureen_pal_window_set_menu(tureen_window *w, const tureen_menu_item *items, size_t count);
/* `done` receives the picked id, or "" if dismissed. */
typedef void (*tureen_popup_done)(void *ctx, tureen_status status, const char *id);
tureen_status tureen_pal_window_popup_menu(tureen_window *w, const tureen_menu_item *items, size_t count,
                                           tureen_popup_done done, void *ctx);

/* ---- drag and drop ------------------------------------------------------ */

tureen_status tureen_pal_window_set_drop(tureen_window *w, int enabled);

/* ---- tray --------------------------------------------------------------- */

/* png NULL keeps the current icon. Items picked call on_menu with w NULL. */
tureen_status tureen_pal_tray_set(const char *tooltip, const uint8_t *png, size_t png_len,
                                  const tureen_menu_item *items, size_t count);
tureen_status tureen_pal_tray_remove(void);

/* ---- HTTP --------------------------------------------------------------- */

typedef struct tureen_http_request {
  const char *method;
  const char *url;
  const char *headers; /* NULL or "Name: value\n" lines */
  const uint8_t *body;
  size_t body_len;
  uint32_t timeout_ms;
  size_t max_bytes; /* larger responses fail with TUREEN_ERROR */
} tureen_http_request;

/* No redirects are followed: a 3xx arrives as is. `headers` holds the
 * response headers as "Name: value\n" lines. `error` is set when status is
 * not TUREEN_OK. */
typedef void (*tureen_http_done)(void *ctx, tureen_status status, int http_status, const char *headers,
                                 const uint8_t *body, size_t len, const char *error);
/* Returns a handle for tureen_pal_http_cancel, or 0 (then `done` is not called). */
uint64_t tureen_pal_http_request(const tureen_http_request *r, tureen_http_done done, void *ctx);
/* `done` still runs once, with an error status. */
void tureen_pal_http_cancel(uint64_t handle);

/* ---- single instance (deep links) -------------------------------------- */

/* Receives the URLs a later launch of the same app forwarded, on the main
 * thread. The URLs are untrusted strings. */
typedef void (*tureen_open_urls_fn)(void *ctx, const char *const *urls, size_t count);
/* Claims `app_id` for this user's session. Returns 0 if this process is the
 * first instance (later launches send their URLs to `fn`), 1 if another
 * instance is running and received `urls` (the caller should exit), and -1
 * if the platform cannot tell (the caller runs as a separate instance).
 * Callable before tureen_pal_init. */
int tureen_pal_single_instance(const char *app_id, const char *const *urls, size_t count, tureen_open_urls_fn fn,
                               void *ctx);

#ifdef __cplusplus
}
#endif

#endif /* TUREEN_PAL_MODULES_H */
