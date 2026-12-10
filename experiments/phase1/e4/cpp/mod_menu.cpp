// menu module (std tier): a menu bar on the main window. Mirrors
// ../zig/mod_menu.zig.
#include <gtk/gtk.h>

#include <cstdio>
#include <string>

#include "api.h"

namespace {
const tureen_api *A;
GtkWidget *bar = nullptr;

void ping(const uint8_t *, size_t, tureen_reply *r) { tureen::reply(A, r, true, "menu"); }

void on_activate(GtkMenuItem *item, gpointer) { std::printf("MENU %s\n", gtk_menu_item_get_label(item)); }

// arg: labels separated by "\n"; replaces the menu bar.
void set(const uint8_t *arg, size_t len, tureen_reply *r) {
  auto *box = static_cast<GtkWidget *>(A->main_box());
  if (!box) return tureen::reply(A, r, false, "no_window");
  if (bar) gtk_widget_destroy(bar);
  bar = gtk_menu_bar_new();
  int count = 0;
  std::string_view rest = tureen::view(arg, len);
  while (true) {
    size_t end = rest.find('\n');
    std::string_view label = rest.substr(0, end);
    if (!label.empty()) {
      tureen::CStr l(label);
      GtkWidget *item = gtk_menu_item_new_with_label(l.get());
      g_signal_connect(item, "activate", G_CALLBACK(on_activate), nullptr);
      gtk_menu_shell_append(GTK_MENU_SHELL(bar), item);
      count++;
    }
    if (end == std::string_view::npos) break;
    rest = rest.substr(end + 1);
  }
  gtk_box_pack_start(GTK_BOX(box), bar, FALSE, FALSE, 0);
  gtk_box_reorder_child(GTK_BOX(box), bar, 0);
  gtk_widget_show_all(bar);
  tureen::reply(A, r, true, std::to_string(count));
}

void init(const tureen_api *a) {
  A = a;
  a->register_op("menu.ping", &ping);
  a->register_op("menu.set", &set);
}
}  // namespace

TUREEN_MODULE(menu)
