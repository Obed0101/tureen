// clipboard module (std tier): GTK clipboard, text only. Mirrors
// ../zig/mod_clipboard.zig.
#include <gtk/gtk.h>

#include "api.h"

namespace {
const tureen_api *A;

GtkClipboard *clipboard() { return gtk_clipboard_get(gdk_atom_intern_static_string("CLIPBOARD")); }

void ping(const uint8_t *, size_t, tureen_reply *r) { tureen::reply(A, r, true, "clipboard"); }

void write_text(const uint8_t *arg, size_t len, tureen_reply *r) {
  if (len > (1u << 20)) return tureen::reply(A, r, false, "too_large");
  gtk_clipboard_set_text(clipboard(), reinterpret_cast<const char *>(arg), static_cast<gint>(len));
  tureen::reply(A, r, true, "");
}

void read_text(const uint8_t *, size_t, tureen_reply *r) {
  gchar *t = gtk_clipboard_wait_for_text(clipboard());
  if (!t) return tureen::reply(A, r, true, "");
  tureen::reply(A, r, true, t);
  g_free(t);
}

void init(const tureen_api *a) {
  A = a;
  a->register_op("clipboard.ping", &ping);
  a->register_op("clipboard.writeText", &write_text);
  a->register_op("clipboard.readText", &read_text);
}
}  // namespace

TUREEN_MODULE(clipboard)
