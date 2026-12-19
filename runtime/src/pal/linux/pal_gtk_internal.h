// Shared between the GTK PAL files (pal_gtk.cpp, pal_gtk_modules.cpp).
#pragma once
#include <gtk/gtk.h>
#include <webkit2/webkit2.h>

#include <functional>
#include <set>

#include "../../safety/handle.h"
#include "../../safety/owned.h"
#include "tureen/pal.h"

// Releases one GObject reference.
struct tureen_gobject_unref {
  void operator()(void *p) const noexcept { g_object_unref(p); }
};

// Owned by the window registry in pal_gtk.cpp (window_registry.h); destroyed
// from the toplevel's "destroy" signal. GTK owns the toplevel `win` and the
// widgets inside it. Callbacks never hold a pointer to this struct: they get
// `self` as user_data (tureen_gtk_window_from_context).
struct tureen_window {
  tureen::safety::Handle<tureen_window> self;
  GtkWidget *win = nullptr;
  GtkWidget *box = nullptr;      // menu bar above the view
  GtkWidget *menubar = nullptr;  // menu module; null without a menu
  GtkAccelGroup *accel = nullptr;
  // A strong reference, so the view lives at least as long as this struct.
  tureen::safety::Owned<WebKitWebView, tureen_gobject_unref> view;
  void (*initial_load)(int) = nullptr;
  std::set<tureen_reply *> replies;
  std::set<tureen_scheme_request *> requests;
  // Pending dialogs and popups: called with closing = true when the window goes.
  std::set<std::function<void()> *> pending;
  bool drop_enabled = false;
  bool drag_inside = false;  // a file drag is over the view (Linux reports no enter signal)
  // Size asked with set_size and not yet confirmed by a configure event:
  // gtk_window_resize is asynchronous, so get_size reports it meanwhile.
  int want_w = 0, want_h = 0;
  gint64 want_at = 0;
  // Last geometry seen in a configure event. The state getters use it while
  // the window is being destroyed, when GTK no longer reports a position.
  int last_x = 0, last_y = 0, last_w = 0, last_h = 0;
  bool prevent_overflow = false;
  bool closing = false;
};

bool tureen_gtk_known(tureen_window *w);
// The live window for a callback's user_data, or nullptr if it is gone.
tureen_window *tureen_gtk_window_from_context(gpointer ctx);
void tureen_gtk_window_destroyed(tureen_window *w);
/* Asks the core for permission to quit (the P4b gate); the core quits when
   it allows. Returns the callback result, 1 when there is no callback. */
int tureen_gtk_request_quit(void);
void tureen_gtk_drag_data_received(GtkWidget *view, GdkDragContext *ctx, gint x, gint y, GtkSelectionData *data,
                                   guint info, guint time, gpointer window_ctx);
gboolean tureen_gtk_drag_motion(GtkWidget *view, GdkDragContext *ctx, gint x, gint y, guint time, gpointer window_ctx);
void tureen_gtk_drag_leave(GtkWidget *view, GdkDragContext *ctx, guint time, gpointer window_ctx);

// pal_gtk_memory.cpp
void tureen_gtk_configure_view(WebKitSettings *s);
void tureen_gtk_page_loaded();
