// Standard-module PAL for platforms without an implementation yet (Windows,
// macOS): every service reports TUREEN_UNSUPPORTED, as pal_modules.h allows.
#include "tureen/pal_modules.h"

extern "C" {

void tureen_pal_set_module_callbacks(const tureen_pal_module_callbacks *) {}

tureen_status tureen_pal_dialog_file(tureen_window *, const tureen_file_dialog *, tureen_file_dialog_done, void *) {
  return TUREEN_UNSUPPORTED;
}

tureen_status tureen_pal_dialog_message(tureen_window *, const char *, const char *, tureen_message_kind, int,
                                        tureen_message_done, void *) {
  return TUREEN_UNSUPPORTED;
}

tureen_status tureen_pal_clipboard_read(tureen_clip_kind, tureen_clip_done, void *) { return TUREEN_UNSUPPORTED; }

tureen_status tureen_pal_clipboard_write(tureen_clip_kind, const uint8_t *, size_t, const char *) {
  return TUREEN_UNSUPPORTED;
}

tureen_status tureen_pal_open_uri(const char *) { return TUREEN_UNSUPPORTED; }

int tureen_pal_notification_state(void) { return -1; }
int tureen_pal_single_instance(const char *, const char *const *, size_t, tureen_open_urls_fn, void *) { return -1; }

tureen_status tureen_pal_notification_show(const char *, const char *, uint64_t *) { return TUREEN_UNSUPPORTED; }

tureen_status tureen_pal_window_set_menu(tureen_window *, const tureen_menu_item *, size_t) {
  return TUREEN_UNSUPPORTED;
}

tureen_status tureen_pal_window_popup_menu(tureen_window *, const tureen_menu_item *, size_t, tureen_popup_done,
                                           void *) {
  return TUREEN_UNSUPPORTED;
}

tureen_status tureen_pal_window_set_drop(tureen_window *, int) { return TUREEN_UNSUPPORTED; }

tureen_status tureen_pal_tray_set(const char *, const uint8_t *, size_t, const tureen_menu_item *, size_t) {
  return TUREEN_UNSUPPORTED;
}

tureen_status tureen_pal_tray_remove(void) { return TUREEN_OK; }

uint64_t tureen_pal_http_request(const tureen_http_request *, tureen_http_done, void *) { return 0; }

void tureen_pal_http_cancel(uint64_t) {}

}  // extern "C"
