// dialog module (std tier): native file chooser and message dialog. Modal,
// so the functional test only pings it. Mirrors ../zig/mod_dialog.zig.
#include <gtk/gtk.h>

#include "api.h"

namespace {
const tureen_api *A;
using tureen::CStr;

void ping(const uint8_t *, size_t, tureen_reply *r) { tureen::reply(A, r, true, "dialog"); }

void chooser(const uint8_t *arg, size_t len, tureen_reply *r, GtkFileChooserAction action, const char *accept) {
  CStr title(tureen::view(arg, len));
  GtkFileChooserNative *d = gtk_file_chooser_native_new(
      title.get(), GTK_WINDOW(A->main_window()), action, accept, "_Cancel");
  gchar *f = nullptr;
  if (gtk_native_dialog_run(GTK_NATIVE_DIALOG(d)) == GTK_RESPONSE_ACCEPT)
    f = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
  g_object_unref(d);
  tureen::reply(A, r, true, f ? f : "");
  g_free(f);
}

void open(const uint8_t *arg, size_t len, tureen_reply *r) { chooser(arg, len, r, GTK_FILE_CHOOSER_ACTION_OPEN, "_Open"); }
void save(const uint8_t *arg, size_t len, tureen_reply *r) { chooser(arg, len, r, GTK_FILE_CHOOSER_ACTION_SAVE, "_Save"); }

void message(const uint8_t *arg, size_t len, tureen_reply *r, GtkMessageType kind, GtkButtonsType buttons) {
  CStr text(tureen::view(arg, len));
  GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(A->main_window()), GTK_DIALOG_MODAL, kind, buttons, "%s", text.get());
  int res = gtk_dialog_run(GTK_DIALOG(d));
  gtk_widget_destroy(d);
  tureen::reply(A, r, true, res == GTK_RESPONSE_OK ? "ok" : "cancel");
}

void info(const uint8_t *arg, size_t len, tureen_reply *r) { message(arg, len, r, GTK_MESSAGE_INFO, GTK_BUTTONS_OK); }
void confirm(const uint8_t *arg, size_t len, tureen_reply *r) { message(arg, len, r, GTK_MESSAGE_QUESTION, GTK_BUTTONS_OK_CANCEL); }

void init(const tureen_api *a) {
  A = a;
  a->register_op("dialog.ping", &ping);
  a->register_op("dialog.open", &open);
  a->register_op("dialog.save", &save);
  a->register_op("dialog.message", &info);
  a->register_op("dialog.confirm", &confirm);
}
}  // namespace

TUREEN_MODULE(dialog)
