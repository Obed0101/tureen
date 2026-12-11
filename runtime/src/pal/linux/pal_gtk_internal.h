// Shared between the GTK PAL files (pal_gtk.cpp, pal_gtk_modules.cpp).
#pragma once
#include <gtk/gtk.h>
#include <webkit2/webkit2.h>

#include <functional>
#include <set>

#include "tureen/pal.h"

struct tureen_window {
  GtkWidget *win = nullptr;
  GtkWidget *box = nullptr;      // menu bar above the view
  GtkWidget *menubar = nullptr;  // menu module; null without a menu
  GtkAccelGroup *accel = nullptr;
  WebKitWebView *view = nullptr;
  void (*initial_load)(int) = nullptr;
  std::set<tureen_reply *> replies;
  std::set<tureen_scheme_request *> requests;
  // Pending dialogs and popups: called with closing = true when the window goes.
  std::set<std::function<void()> *> pending;
  bool drop_enabled = false;
  // Size asked with set_size and not yet confirmed by a configure event:
  // gtk_window_resize is asynchronous, so get_size reports it meanwhile.
  int want_w = 0, want_h = 0;
  gint64 want_at = 0;
  bool closing = false;
};

bool tureen_gtk_known(tureen_window *w);
void tureen_gtk_window_destroyed(tureen_window *w);
void tureen_gtk_drag_data_received(GtkWidget *view, GdkDragContext *ctx, gint x, gint y, GtkSelectionData *data,
                                   guint info, guint time, gpointer w);

// pal_gtk_memory.cpp
void tureen_gtk_configure_view(WebKitSettings *s);
void tureen_gtk_page_loaded();
