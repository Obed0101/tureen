// Linux PAL for the standard modules (include/tureen/pal_modules.h):
//  - dialogs:       GtkFileChooserNative (portal when available), GtkMessageDialog
//  - clipboard:     GtkClipboard (text, text/html, image/png)
//  - shell:         g_app_info_launch_default_for_uri, FileManager1.ShowItems
//  - appearance:    no theme-independent accent color (returns null)
//  - notifications: org.freedesktop.Notifications over GDBus
//  - menus:         GtkMenuBar above the WebView, GtkMenu popups
//  - drops:         drag-motion, drag-leave and drag-data-received on the WebView (text/uri-list)
//  - tray:          StatusNotifierItem + com.canonical.dbusmenu over GDBus
//  - http:          libsoup 3, no automatic redirects
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <libsoup/soup.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "async_ops.h"
#include "pal_gtk_internal.h"
#include "tray_pixels.h"
#include "../../safety/byte_view.h"
#include "tureen/pal_modules.h"

namespace {

using tureen::gtk::AbiCallback;
using tureen::gtk::AsyncOps;
using tureen::safety::Handle;
using tureen::safety::Owned;

tureen_pal_module_callbacks g_mcb{};

template <class T>
tureen::safety::Span<const T> borrowed(const T *data, size_t count) {
  // SAFETY: the PAL descriptor or GTK owner supplies the element count
  // and keeps the array live for the duration of this synchronous call.
  TUREEN_UNSAFE_BEGIN("borrowed GTK and PAL arrays");
  return tureen::safety::Span<const T>::from_raw(data, data ? count : 0);
  TUREEN_UNSAFE_END();
}

// Each kind of in-flight operation lives in its own table (async_ops.h).
// The tables are function-local statics: they are built after main starts,
// so they are destroyed before the window registry in pal_gtk.cpp, which
// their operations still look up on the way out.
template <class Op>
AsyncOps<Op> &ops() {
  static AsyncOps<Op> table;
  return table;
}

// Frees signal-handler data when GLib destroys the closure. Only
// connect_owned() hands data to it.
template <class T>
void delete_closure_data(gpointer data, GClosure *) {
  std::unique_ptr<T> owned(static_cast<T *>(data));
}

// Connects handler to signal and gives GLib ownership of data: it is freed
// with the closure (when the handler is disconnected or the instance dies).
template <class T>
gulong connect_owned(gpointer instance, const char *signal, GCallback handler, std::unique_ptr<T> data) {
  return g_signal_connect_data(instance, signal, handler, data.release(), delete_closure_data<T>, GConnectFlags(0));
}

// ---- pending operations that must finish when their window closes ----

// A close hook in the window's `pending` set. It owns the hook and refers to
// the window by handle, so it never touches a window that is gone.
class PendingClose {
 public:
  PendingClose() = default;
  PendingClose(const PendingClose &) = delete;
  PendingClose &operator=(const PendingClose &) = delete;
  ~PendingClose() { detach(); }

  void attach(tureen_window *w, std::function<void()> on_close) {
    detach();
    window_ = w->self;
    hook_ = std::make_unique<std::function<void()>>(std::move(on_close));
    w->pending.insert(hook_.get());
  }

  void detach() {
    if (!hook_) return;
    if (tureen_window *w = tureen_gtk_window_from_context(window_.to_context())) w->pending.erase(hook_.get());
    hook_.reset();
    window_ = {};
  }

 private:
  Handle<tureen_window> window_;
  std::unique_ptr<std::function<void()>> hook_;
};

// ---- dialogs ----

struct FileDialog {
  Owned<GtkFileChooserNative, tureen_gobject_unref> native;
  AbiCallback<tureen_file_dialog_done> done;
  PendingClose pending;
  gulong response = 0;

  ~FileDialog() { disconnect(); }
  void disconnect() {
    if (response) g_signal_handler_disconnect(native.get(), response);
    response = 0;
  }
  void finish(tureen_status st, const std::vector<std::string> &paths) {
    pending.detach();
    std::vector<const char *> p;
    for (const auto &s : paths) p.push_back(s.c_str());
    done(st, p.data(), p.size());
  }
};

void on_file_response(GtkNativeDialog *d, gint response, gpointer ctx) {
  std::unique_ptr<FileDialog> fd = ops<FileDialog>().take(Handle<FileDialog>::from_context(ctx));
  if (!fd) return;
  fd->disconnect();
  std::vector<std::string> paths;
  if (response == GTK_RESPONSE_ACCEPT) {
    GSList *files = gtk_file_chooser_get_files(GTK_FILE_CHOOSER(d));
    for (GSList *l = files; l; l = l->next) {
      char *p = g_file_get_path(G_FILE(l->data));
      if (p) paths.emplace_back(p);
      g_free(p);
    }
    g_slist_free_full(files, g_object_unref);
  }
  fd->finish(TUREEN_OK, paths);
}  // fd drops the dialog reference

struct MessageDialog {
  // Our own reference; GTK keeps the toplevel alive until it is destroyed.
  Owned<GtkWidget, tureen_gobject_unref> dialog;
  AbiCallback<tureen_message_done> done;
  PendingClose pending;
  gulong response = 0;

  ~MessageDialog() { disconnect(); }
  void disconnect() {
    if (response) g_signal_handler_disconnect(dialog.get(), response);
    response = 0;
  }
  // Runs the completion once, then destroys the widget. The caller holds
  // the owner, which drops the last reference.
  void finish(tureen_status st, int answer) {
    pending.detach();
    disconnect();
    done(st, answer);
    gtk_widget_destroy(dialog.get());
  }
};

void on_message_response(GtkDialog *, gint response, gpointer ctx) {
  std::unique_ptr<MessageDialog> md = ops<MessageDialog>().take(Handle<MessageDialog>::from_context(ctx));
  if (!md) return;
  md->finish(TUREEN_OK, response == GTK_RESPONSE_OK || response == GTK_RESPONSE_YES ? 1 : 0);
}

// ---- clipboard ----

struct ClipRead {
  AbiCallback<tureen_clip_done> done;
};

// Owned by GTK from a successful gtk_clipboard_set_with_data until clip_clear.
struct ClipData {
  std::string data, alt;
  tureen_clip_kind kind;
};

void clip_get(GtkClipboard *, GtkSelectionData *sel, guint info, gpointer p) {
  auto *cd = static_cast<ClipData *>(p);
  if (info == 1) {  // text alternative
    gtk_selection_data_set_text(sel, cd->alt.c_str(), static_cast<gint>(cd->alt.size()));
    return;
  }
  GdkAtom target = gtk_selection_data_get_target(sel);
  gtk_selection_data_set(sel, target, 8, tureen::safety::pal_data(cd->data),
                         static_cast<gint>(cd->data.size()));
}

// GTK calls this exactly once for data it accepted: take the owner back.
void clip_clear(GtkClipboard *, gpointer p) { std::unique_ptr<ClipData> owned(static_cast<ClipData *>(p)); }

// ---- menus ----

// "Ctrl+Shift+S" -> "<Control><Shift>s"
std::string gtk_accel(const char *a) {
  std::string in = a ? a : "", out, part;
  std::vector<std::string> parts;
  for (char c : in + "+") {
    if (c == '+' && !part.empty()) {
      parts.push_back(part);
      part.clear();
    } else if (c != '+') {
      part += c;
    }
  }
  for (size_t i = 0; i < parts.size(); i++) {
    std::string p = parts[i];
    if (i + 1 < parts.size()) {
      if (p == "Ctrl" || p == "Control" || p == "CmdOrCtrl") out += "<Control>";
      else if (p == "Shift") out += "<Shift>";
      else if (p == "Alt") out += "<Alt>";
      else if (p == "Super" || p == "Meta") out += "<Super>";
      else return {};
    } else {
      if (p.size() == 1) p[0] = static_cast<char>(g_ascii_tolower(p[0]));
      out += p;
    }
  }
  return out;
}

struct Popup;

// Owned by the item's "activate" closure (connect_owned).
struct ItemData {
  Handle<tureen_window> window;  // menu bar items
  std::string id;
  std::string role;
  Handle<Popup> popup;  // popup items: the popup that records the choice
};

bool gtk_role_supported(const std::string &role) {
  return role == "about" || role == "quit" || role == "close" || role == "minimize" || role == "zoom" ||
         role == "fullscreen" || role == "undo" || role == "redo" || role == "cut" || role == "copy" ||
         role == "paste" || role == "selectAll";
}

void run_role(const ItemData *d) {
  tureen_window *w = tureen_gtk_window_from_context(d->window.to_context());
  if (!w || !tureen_gtk_known(w)) return;
  const std::string &r = d->role;
  auto edit = [w](const char *command) {
    if (w->view.get()) webkit_web_view_execute_editing_command(w->view.get(), command);
  };
  if (r == "undo") edit("Undo");
  else if (r == "redo") edit("Redo");
  else if (r == "cut") edit("Cut");
  else if (r == "copy") edit("Copy");
  else if (r == "paste") edit("Paste");
  else if (r == "selectAll") edit("SelectAll");
  else if (r == "about") {
    const char *name = g_get_application_name();
    if (!name) name = g_get_prgname();
    gtk_show_about_dialog(GTK_WINDOW(w->win), "program-name", name ? name : "Tureen", nullptr);
  } else if (r == "quit") {
    tureen_gtk_request_quit();
  } else if (r == "close") {
    gtk_window_close(GTK_WINDOW(w->win));  // emits delete-event: the P4b gate
  } else if (r == "minimize") {
    gtk_window_iconify(GTK_WINDOW(w->win));
  } else if (r == "zoom") {
    if (gtk_window_is_maximized(GTK_WINDOW(w->win))) gtk_window_unmaximize(GTK_WINDOW(w->win));
    else gtk_window_maximize(GTK_WINDOW(w->win));
  } else if (r == "fullscreen") {
    gtk_window_fullscreen(GTK_WINDOW(w->win));
  }
}

struct Popup {
  Owned<GtkWidget, tureen_gobject_unref> menu;
  AbiCallback<tureen_popup_done> done;
  std::string choice;
  PendingClose pending;
  gulong deactivate = 0;
  guint idle = 0;

  ~Popup() {
    if (idle) g_source_remove(idle);
    if (deactivate) g_signal_handler_disconnect(menu.get(), deactivate);
  }
};

// Completes a popup that was taken from its table: runs `done` once,
// destroys the menu and frees the state.
void popup_dispose(std::unique_ptr<Popup> p, tureen_status st) {
  if (!p) return;
  if (p->idle) g_source_remove(p->idle);
  p->idle = 0;
  if (p->deactivate) g_signal_handler_disconnect(p->menu.get(), p->deactivate);
  p->deactivate = 0;
  p->pending.detach();
  p->done(st, p->choice.c_str());
  gtk_widget_destroy(p->menu.get());
}

void on_item_activate(GtkMenuItem *, gpointer p) {
  const auto *d = static_cast<const ItemData *>(p);
  if (!d->role.empty()) return run_role(d);
  if (d->popup.valid()) {
    if (Popup *popup = ops<Popup>().get(d->popup)) popup->choice = d->id;
    return;
  }
  tureen_window *w = tureen_gtk_window_from_context(d->window.to_context());
  if (g_mcb.on_menu && w && tureen_gtk_known(w)) g_mcb.on_menu(g_mcb.ctx, w, d->id.c_str());
}

void fill_menu(GtkMenuShell *shell, const tureen_menu_item *items, size_t count, Handle<tureen_window> window,
               GtkAccelGroup *accel, Handle<Popup> popup) {
  for (const auto &m : borrowed(items, count)) {
    GtkWidget *item;
    if (m.label && std::strcmp(m.label, "-") == 0) {
      item = gtk_separator_menu_item_new();
    } else {
      item = m.checked >= 0 ? gtk_check_menu_item_new_with_mnemonic(m.label) : gtk_menu_item_new_with_mnemonic(m.label);
      if (m.checked >= 0) gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(item), m.checked ? TRUE : FALSE);
      gtk_widget_set_sensitive(item, m.enabled ? TRUE : FALSE);
      const bool role = m.role && *m.role && std::strcmp(m.role, "app") != 0;
      if (m.items) {
        // A non-null items pointer is a submenu even when it is empty.
        GtkWidget *sub = gtk_menu_new();
        if (accel) gtk_menu_set_accel_group(GTK_MENU(sub), accel);
        fill_menu(GTK_MENU_SHELL(sub), m.items, m.count, window, accel, popup);
        gtk_menu_item_set_submenu(GTK_MENU_ITEM(item), sub);
      } else if (role && !gtk_role_supported(m.role)) {
        // No direct GTK action: show the label, visibly unavailable, rather
        // than triggering something else.
        gtk_widget_set_sensitive(item, FALSE);
      } else if (role) {
        connect_owned(item, "activate", G_CALLBACK(on_item_activate),
                      std::make_unique<ItemData>(ItemData{window, {}, m.role, {}}));
      } else if (m.id && *m.id) {
        connect_owned(item, "activate", G_CALLBACK(on_item_activate),
                      std::make_unique<ItemData>(ItemData{window, m.id, {}, popup}));
      }
      if (accel && !role && m.accelerator) {
        guint key = 0;
        GdkModifierType mods{};
        std::string a = gtk_accel(m.accelerator);
        if (!a.empty()) gtk_accelerator_parse(a.c_str(), &key, &mods);
        if (key) gtk_widget_add_accelerator(item, "activate", accel, key, mods, GTK_ACCEL_VISIBLE);
      }
    }
    gtk_widget_show(item);
    gtk_menu_shell_append(shell, item);
  }
}

// ---- D-Bus: notifications and tray ----

GDBusConnection *session_bus() {
  static GDBusConnection *bus = nullptr;
  static bool tried = false;
  if (!tried) {
    tried = true;
    bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
  }
  return bus;
}

bool name_has_owner(const char *name) {
  GDBusConnection *bus = session_bus();
  if (!bus) return false;
  GVariant *r = g_dbus_connection_call_sync(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                                            "org.freedesktop.DBus", "NameHasOwner", g_variant_new("(s)", name),
                                            G_VARIANT_TYPE("(b)"), G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, nullptr);
  if (!r) return false;
  gboolean b = FALSE;
  g_variant_get(r, "(b)", &b);
  g_variant_unref(r);
  return b;
}

uint64_t g_next_note = 1;
// Carries our notification id through the D-Bus reply's user_data as a
// number (Handle::to_context), never as a pointer.
using NoteTag = Handle<struct NoteCall>;
std::map<uint32_t, uint64_t> g_note_ids;  // server id -> our id
guint g_note_signal = 0;

void on_note_action(GDBusConnection *, const gchar *, const gchar *, const gchar *, const gchar *, GVariant *params,
                    gpointer) {
  guint32 server = 0;
  const gchar *action = nullptr;
  g_variant_get(params, "(u&s)", &server, &action);
  auto it = g_note_ids.find(server);
  if (it == g_note_ids.end()) return;
  if (g_mcb.on_notification_click) g_mcb.on_notification_click(g_mcb.ctx, it->second);
}

// Tray state.
struct TrayItem {
  int32_t id = 0, parent = 0;
  std::string label, action_id, accel;
  bool enabled = true, separator = false;
  int checked = -1;
  std::vector<int32_t> children;
};

struct Tray {
  guint owner = 0, item_reg = 0, menu_reg = 0;
  std::string bus_name, tooltip;
  std::vector<uint8_t> argb;  // big-endian ARGB32
  int width = 0, height = 0;
  std::vector<TrayItem> items;  // index = id; 0 is the root
  uint32_t revision = 1;
  bool registered = false;
};
std::unique_ptr<Tray> g_tray;

constexpr const char *kItemXml =
    "<node><interface name='org.kde.StatusNotifierItem'>"
    "<property name='Category' type='s' access='read'/><property name='Id' type='s' access='read'/>"
    "<property name='Title' type='s' access='read'/><property name='Status' type='s' access='read'/>"
    "<property name='IconName' type='s' access='read'/>"
    "<property name='IconPixmap' type='a(iiay)' access='read'/>"
    "<property name='ToolTip' type='(sa(iiay)ss)' access='read'/>"
    "<property name='ItemIsMenu' type='b' access='read'/><property name='Menu' type='o' access='read'/>"
    "<method name='Activate'><arg type='i' direction='in'/><arg type='i' direction='in'/></method>"
    "<method name='SecondaryActivate'><arg type='i' direction='in'/><arg type='i' direction='in'/></method>"
    "<method name='ContextMenu'><arg type='i' direction='in'/><arg type='i' direction='in'/></method>"
    "<method name='Scroll'><arg type='i' direction='in'/><arg type='s' direction='in'/></method>"
    "<signal name='NewIcon'/><signal name='NewToolTip'/><signal name='NewTitle'/>"
    "</interface></node>";

constexpr const char *kMenuXml =
    "<node><interface name='com.canonical.dbusmenu'>"
    "<property name='Version' type='u' access='read'/><property name='TextDirection' type='s' access='read'/>"
    "<property name='Status' type='s' access='read'/><property name='IconThemePath' type='as' access='read'/>"
    "<method name='GetLayout'><arg type='i' direction='in'/><arg type='i' direction='in'/>"
    "<arg type='as' direction='in'/><arg type='u' direction='out'/><arg type='(ia{sv}av)' direction='out'/></method>"
    "<method name='GetGroupProperties'><arg type='ai' direction='in'/><arg type='as' direction='in'/>"
    "<arg type='a(ia{sv})' direction='out'/></method>"
    "<method name='GetProperty'><arg type='i' direction='in'/><arg type='s' direction='in'/>"
    "<arg type='v' direction='out'/></method>"
    "<method name='Event'><arg type='i' direction='in'/><arg type='s' direction='in'/>"
    "<arg type='v' direction='in'/><arg type='u' direction='in'/></method>"
    "<method name='EventGroup'><arg type='a(isvu)' direction='in'/><arg type='ai' direction='out'/></method>"
    "<method name='AboutToShow'><arg type='i' direction='in'/><arg type='b' direction='out'/></method>"
    "<method name='AboutToShowGroup'><arg type='ai' direction='in'/><arg type='ai' direction='out'/>"
    "<arg type='ai' direction='out'/></method>"
    "<signal name='LayoutUpdated'><arg type='u'/><arg type='i'/></signal>"
    "<signal name='ItemsPropertiesUpdated'><arg type='a(ia{sv})'/><arg type='a(ias)'/></signal>"
    "</interface></node>";

GVariant *pixmaps() {
  GVariantBuilder b;
  g_variant_builder_init(&b, G_VARIANT_TYPE("a(iiay)"));
  if (g_tray && !g_tray->argb.empty()) {
    GVariant *bytes = g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE, g_tray->argb.data(), g_tray->argb.size(), 1);
    g_variant_builder_add(&b, "(ii@ay)", g_tray->width, g_tray->height, bytes);
  }
  return g_variant_builder_end(&b);
}

GVariant *item_props(const TrayItem &it) {
  GVariantBuilder b;
  g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
  if (it.id == 0) {
    g_variant_builder_add(&b, "{sv}", "children-display", g_variant_new_string("submenu"));
  } else if (it.separator) {
    g_variant_builder_add(&b, "{sv}", "type", g_variant_new_string("separator"));
  } else {
    g_variant_builder_add(&b, "{sv}", "label", g_variant_new_string(it.label.c_str()));
    g_variant_builder_add(&b, "{sv}", "enabled", g_variant_new_boolean(it.enabled));
    if (it.checked >= 0) {
      g_variant_builder_add(&b, "{sv}", "toggle-type", g_variant_new_string("checkmark"));
      g_variant_builder_add(&b, "{sv}", "toggle-state", g_variant_new_int32(it.checked));
    }
    if (!it.children.empty()) g_variant_builder_add(&b, "{sv}", "children-display", g_variant_new_string("submenu"));
  }
  return g_variant_builder_end(&b);
}

GVariant *layout(int32_t id, int depth) {
  const TrayItem &it = g_tray->items[static_cast<size_t>(id)];
  GVariantBuilder kids;
  g_variant_builder_init(&kids, G_VARIANT_TYPE("av"));
  if (depth != 0)
    for (int32_t c : it.children) g_variant_builder_add(&kids, "v", layout(c, depth < 0 ? -1 : depth - 1));
  return g_variant_new("(i@a{sv}@av)", id, item_props(it), g_variant_builder_end(&kids));
}

void item_method(GDBusConnection *, const gchar *, const gchar *, const gchar *, const gchar *method, GVariant *,
                 GDBusMethodInvocation *inv, gpointer) {
  if (std::strcmp(method, "Activate") == 0 && g_mcb.on_tray_click) g_mcb.on_tray_click(g_mcb.ctx);
  g_dbus_method_invocation_return_value(inv, nullptr);
}

GVariant *item_prop(GDBusConnection *, const gchar *, const gchar *, const gchar *, const gchar *name, GError **,
                    gpointer) {
  if (!g_tray) return nullptr;
  if (!std::strcmp(name, "Category")) return g_variant_new_string("ApplicationStatus");
  if (!std::strcmp(name, "Id")) return g_variant_new_string(g_get_prgname() ? g_get_prgname() : "tureen");
  if (!std::strcmp(name, "Title")) return g_variant_new_string(g_tray->tooltip.c_str());
  if (!std::strcmp(name, "Status")) return g_variant_new_string("Active");
  if (!std::strcmp(name, "IconName")) return g_variant_new_string("");
  if (!std::strcmp(name, "IconPixmap")) return pixmaps();
  if (!std::strcmp(name, "ToolTip"))
    return g_variant_new("(s@a(iiay)ss)", "", pixmaps(), g_tray->tooltip.c_str(), "");
  if (!std::strcmp(name, "ItemIsMenu")) return g_variant_new_boolean(FALSE);
  if (!std::strcmp(name, "Menu")) return g_variant_new_object_path("/MenuBar");
  return nullptr;
}

void menu_method(GDBusConnection *, const gchar *, const gchar *, const gchar *, const gchar *method, GVariant *p,
                 GDBusMethodInvocation *inv, gpointer) {
  if (!g_tray) return g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.DBus.Error.Failed", "gone");
  auto valid = [](int32_t id) { return id >= 0 && static_cast<size_t>(id) < g_tray->items.size(); };
  if (!std::strcmp(method, "GetLayout")) {
    gint32 parent = 0, depth = -1;
    g_variant_get(p, "(ii^a&s)", &parent, &depth, nullptr);
    if (!valid(parent)) parent = 0;
    g_dbus_method_invocation_return_value(inv, g_variant_new("(u@(ia{sv}av))", g_tray->revision, layout(parent, depth)));
  } else if (!std::strcmp(method, "GetGroupProperties")) {
    GVariantIter *ids = nullptr;
    g_variant_get(p, "(ai^a&s)", &ids, nullptr);
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a(ia{sv})"));
    gint32 id;
    while (g_variant_iter_next(ids, "i", &id))
      if (valid(id)) g_variant_builder_add(&b, "(i@a{sv})", id, item_props(g_tray->items[static_cast<size_t>(id)]));
    g_variant_iter_free(ids);
    g_dbus_method_invocation_return_value(inv, g_variant_new("(@a(ia{sv}))", g_variant_builder_end(&b)));
  } else if (!std::strcmp(method, "GetProperty")) {
    gint32 id;
    const gchar *name;
    g_variant_get(p, "(i&s)", &id, &name);
    GVariant *props = valid(id) ? item_props(g_tray->items[static_cast<size_t>(id)]) : nullptr;
    GVariant *v = props ? g_variant_lookup_value(props, name, nullptr) : nullptr;
    if (props) g_variant_unref(g_variant_ref_sink(props));
    if (!v) return g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.DBus.Error.InvalidArgs", "no such property");
    g_dbus_method_invocation_return_value(inv, g_variant_new("(v)", v));
    g_variant_unref(v);
  } else if (!std::strcmp(method, "Event")) {
    gint32 id;
    const gchar *ev;
    g_variant_get(p, "(i&svu)", &id, &ev, nullptr, nullptr);
    g_dbus_method_invocation_return_value(inv, nullptr);
    if (valid(id) && !std::strcmp(ev, "clicked")) {
      std::string action = g_tray->items[static_cast<size_t>(id)].action_id;
      if (!action.empty() && g_mcb.on_menu) g_mcb.on_menu(g_mcb.ctx, nullptr, action.c_str());
    }
  } else if (!std::strcmp(method, "EventGroup")) {
    GVariantIter *events = nullptr;
    g_variant_get(p, "(a(isvu))", &events);
    std::vector<std::string> actions;
    gint32 id;
    const gchar *ev;
    GVariant *data;
    guint32 ts;
    while (g_variant_iter_next(events, "(i&svu)", &id, &ev, &data, &ts)) {
      if (valid(id) && !std::strcmp(ev, "clicked")) actions.push_back(g_tray->items[static_cast<size_t>(id)].action_id);
      g_variant_unref(data);
    }
    g_variant_iter_free(events);
    g_dbus_method_invocation_return_value(inv, g_variant_new("(@ai)", g_variant_new_array(G_VARIANT_TYPE_INT32, nullptr, 0)));
    for (const auto &a : actions)
      if (!a.empty() && g_mcb.on_menu) g_mcb.on_menu(g_mcb.ctx, nullptr, a.c_str());
  } else if (!std::strcmp(method, "AboutToShow")) {
    g_dbus_method_invocation_return_value(inv, g_variant_new("(b)", FALSE));
  } else if (!std::strcmp(method, "AboutToShowGroup")) {
    g_dbus_method_invocation_return_value(inv, g_variant_new("(@ai@ai)", g_variant_new_array(G_VARIANT_TYPE_INT32, nullptr, 0),
                                                             g_variant_new_array(G_VARIANT_TYPE_INT32, nullptr, 0)));
  } else {
    g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.DBus.Error.UnknownMethod", method);
  }
}

GVariant *menu_prop(GDBusConnection *, const gchar *, const gchar *, const gchar *, const gchar *name, GError **,
                    gpointer) {
  if (!std::strcmp(name, "Version")) return g_variant_new_uint32(3);
  if (!std::strcmp(name, "TextDirection")) return g_variant_new_string("ltr");
  if (!std::strcmp(name, "Status")) return g_variant_new_string("normal");
  if (!std::strcmp(name, "IconThemePath")) return g_variant_new_strv(nullptr, 0);
  return nullptr;
}

void add_tray_items(const tureen_menu_item *items, size_t count, int32_t parent) {
  for (const auto &item : borrowed(items, count)) {
    TrayItem t;
    t.id = static_cast<int32_t>(g_tray->items.size());
    t.parent = parent;
    t.separator = item.label && !std::strcmp(item.label, "-");
    t.label = item.label ? item.label : "";
    t.action_id = item.id ? item.id : "";
    t.enabled = item.enabled != 0;
    t.checked = item.checked;
    g_tray->items.push_back(t);
    g_tray->items[static_cast<size_t>(parent)].children.push_back(t.id);
    if (item.count) add_tray_items(item.items, item.count, t.id);
  }
}

void emit_tray(const char *path, const char *iface, const char *sig, GVariant *params) {
  GDBusConnection *bus = session_bus();
  if (bus) g_dbus_connection_emit_signal(bus, nullptr, path, iface, sig, params, nullptr);
}

void register_with_watcher() {
  GDBusConnection *bus = session_bus();
  if (!bus || !g_tray) return;
  GVariant *r = g_dbus_connection_call_sync(
      bus, "org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher", "org.kde.StatusNotifierWatcher",
      "RegisterStatusNotifierItem", g_variant_new("(s)", g_tray->bus_name.c_str()), nullptr, G_DBUS_CALL_FLAGS_NONE,
      2000, nullptr, nullptr);
  if (r) {
    g_variant_unref(r);
    g_tray->registered = true;
  }
}

// ---- http ----

SoupSession *http_session() {
  static SoupSession *s = nullptr;
  if (!s) s = soup_session_new_with_options("user-agent", "Tureen/0.6", "timeout", 0, "idle-timeout", 60, nullptr);
  return s;
}

struct Http {
  uint64_t abi_handle = 0;  // the number returned by tureen_pal_http_request
  Owned<SoupMessage, tureen_gobject_unref> msg;
  Owned<GInputStream, tureen_gobject_unref> stream;
  Owned<GCancellable, tureen_gobject_unref> cancel;
  guint timer = 0;
  bool timed_out = false;
  size_t max_bytes = 0;
  std::string body;
  AbiCallback<tureen_http_done> done;

  ~Http() {
    if (timer) g_source_remove(timer);
  }
};
using HttpId = Handle<Http>;
std::map<uint64_t, HttpId> g_http;  // ABI handle -> operation
uint64_t g_next_http = 1;

// Completes a request that was taken from its table.
void http_finish(std::unique_ptr<Http> h, tureen_status st, const char *error) {
  if (!h) return;
  if (h->timer) g_source_remove(h->timer);
  h->timer = 0;
  int status = 0;
  std::string headers;
  if (st == TUREEN_OK) {
    status = static_cast<int>(soup_message_get_status(h->msg.get()));
    soup_message_headers_foreach(
        soup_message_get_response_headers(h->msg.get()),
        [](const char *name, const char *value, gpointer p) {
          auto *out = static_cast<std::string *>(p);
          *out += name;
          *out += ": ";
          *out += value;
          *out += "\n";
        },
        &headers);
  }
  g_http.erase(h->abi_handle);
  h->done(st, status, headers.c_str(), tureen::safety::pal_data(h->body), h->body.size(), error);
}  // h drops the stream, message and cancellable

void on_http_chunk(GObject *src, GAsyncResult *res, gpointer ctx);

void http_read(HttpId id, Http &h) {
  g_input_stream_read_bytes_async(h.stream.get(), 65536, G_PRIORITY_DEFAULT, h.cancel.get(), on_http_chunk,
                                  id.to_context());
}

void on_http_chunk(GObject *src, GAsyncResult *res, gpointer ctx) {
  HttpId id = HttpId::from_context(ctx);
  GError *err = nullptr;
  GBytes *b = g_input_stream_read_bytes_finish(G_INPUT_STREAM(src), res, &err);
  Http *h = ops<Http>().get(id);
  if (!h) {  // already completed: only release what this call returned
    if (b) g_bytes_unref(b);
    if (err) g_error_free(err);
    return;
  }
  if (!b) {
    std::string e = h->timed_out ? "timed out" : err ? err->message : "read failed";
    if (err) g_error_free(err);
    return http_finish(ops<Http>().take(id), TUREEN_ERROR, e.c_str());
  }
  gsize n = 0;
  const void *d = g_bytes_get_data(b, &n);
  if (n == 0) {
    g_bytes_unref(b);
    return http_finish(ops<Http>().take(id), TUREEN_OK, nullptr);
  }
  if (h->body.size() + n > h->max_bytes) {
    g_bytes_unref(b);
    g_cancellable_cancel(h->cancel.get());
    return http_finish(ops<Http>().take(id), TUREEN_ERROR, "the response is larger than maxBytes");
  }
  h->body.append(static_cast<const char *>(d), n);
  g_bytes_unref(b);
  http_read(id, *h);
}

void on_http_sent(GObject *src, GAsyncResult *res, gpointer ctx) {
  HttpId id = HttpId::from_context(ctx);
  GError *err = nullptr;
  GInputStream *stream = soup_session_send_finish(SOUP_SESSION(src), res, &err);
  Http *h = ops<Http>().get(id);
  if (!h) {  // already completed: only release what this call returned
    if (stream) g_object_unref(stream);
    if (err) g_error_free(err);
    return;
  }
  if (!stream) {
    std::string e = h->timed_out ? "timed out" : err ? err->message : "request failed";
    if (err) g_error_free(err);
    return http_finish(ops<Http>().take(id), TUREEN_ERROR, e.c_str());
  }
  h->stream.reset(stream);
  http_read(id, *h);
}

gboolean on_http_timeout(gpointer ctx) {
  Http *h = ops<Http>().get(HttpId::from_context(ctx));
  if (!h) return G_SOURCE_REMOVE;
  h->timer = 0;
  h->timed_out = true;
  g_cancellable_cancel(h->cancel.get());
  return G_SOURCE_REMOVE;
}

// ---- single instance: the first launch owns the app id on the session bus
// (as GApplication does); later launches call Open with their URLs. ----

AbiCallback<tureen_open_urls_fn> g_single;

constexpr const char *kSingleXml =
    "<node><interface name='dev.tureen.SingleInstance1'>"
    "<method name='Open'><arg type='as' direction='in'/></method>"
    "</interface></node>";
constexpr const char *kSinglePath = "/dev/tureen/SingleInstance";

void single_method(GDBusConnection *, const gchar *, const gchar *, const gchar *, const gchar *method,
                   GVariant *params, GDBusMethodInvocation *inv, gpointer) {
  if (g_strcmp0(method, "Open") != 0) {
    g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.DBus.Error.UnknownMethod", "unknown method");
    return;
  }
  std::vector<std::string> urls;
  GVariantIter *it = nullptr;
  g_variant_get(params, "(as)", &it);
  const gchar *u = nullptr;
  while (urls.size() < 16 && g_variant_iter_next(it, "&s", &u))
    if (std::strlen(u) <= 8192) urls.emplace_back(u);  // D-Bus strings are valid UTF-8
  g_variant_iter_free(it);
  g_dbus_method_invocation_return_value(inv, nullptr);
  std::vector<const char *> p;
  for (const auto &x : urls) p.push_back(x.c_str());
  g_single(p.data(), p.size());
}

}  // namespace

// ---- window hooks (pal_gtk_internal.h) ----

void tureen_gtk_window_destroyed(tureen_window *w) {
  // Each hook fails its operation, which frees the registered copy; run a
  // copy taken out of the set first, so the loop always makes progress.
  while (!w->pending.empty()) {
    auto it = w->pending.begin();
    std::function<void()> close = **it;
    w->pending.erase(it);
    close();
  }
}

void tureen_gtk_drag_data_received(GtkWidget *, GdkDragContext *, gint, gint, GtkSelectionData *data, guint, guint,
                                   gpointer p) {
  auto *w = tureen_gtk_window_from_context(p);
  if (!tureen_gtk_known(w) || !w->drop_enabled || !g_mcb.on_drop) return;
  w->drag_inside = false;
  gchar **uris = gtk_selection_data_get_uris(data);
  if (!uris) return;
  std::vector<std::string> paths;
  for (const auto *uri : borrowed(uris, g_strv_length(uris))) {
    if (paths.size() >= 4096) break;
    gchar *f = g_filename_from_uri(uri, nullptr, nullptr);
    if (f) paths.emplace_back(f);
    g_free(f);
  }
  g_strfreev(uris);
  std::vector<const char *> ptrs;
  for (const auto &s : paths) ptrs.push_back(s.c_str());
  if (!ptrs.empty()) g_mcb.on_drop(g_mcb.ctx, w, ptrs.data(), ptrs.size());
}

namespace {

// GTK has no enter signal: the first drag-motion is the enter, the rest are
// over. GDK hides the file names until the drop, so the phases carry no paths.
bool gtk_offers_files(GdkDragContext *ctx) {
  for (GList *t = gdk_drag_context_list_targets(ctx); t; t = t->next) {
    gchar *name = gdk_atom_name(GDK_POINTER_TO_ATOM(t->data));
    bool files = name && std::strcmp(name, "text/uri-list") == 0;
    g_free(name);
    if (files) return true;
  }
  return false;
}

int gtk_drag_coordinate(tureen_window *w, int value) {
  int scale = gtk_widget_get_scale_factor(GTK_WIDGET(w->view.get()));
  return value * (scale > 0 ? scale : 1);
}

}  // namespace

gboolean tureen_gtk_drag_motion(GtkWidget *, GdkDragContext *ctx, gint x, gint y, guint, gpointer p) {
  auto *w = tureen_gtk_window_from_context(p);
  if (!tureen_gtk_known(w) || !w->drop_enabled || !gtk_offers_files(ctx)) return FALSE;
  int sx = gtk_drag_coordinate(w, x), sy = gtk_drag_coordinate(w, y);
  if (!w->drag_inside) {
    w->drag_inside = true;
    if (g_mcb.on_drag_enter) g_mcb.on_drag_enter(g_mcb.ctx, w, nullptr, 0, 1, sx, sy);
  } else if (g_mcb.on_drag_over) {
    g_mcb.on_drag_over(g_mcb.ctx, w, nullptr, 0, 1, sx, sy);
  }
  return TRUE;
}

void tureen_gtk_drag_leave(GtkWidget *, GdkDragContext *, guint, gpointer p) {
  auto *w = tureen_gtk_window_from_context(p);
  if (!tureen_gtk_known(w) || !w->drag_inside) return;
  w->drag_inside = false;
  if (g_mcb.on_drag_leave) g_mcb.on_drag_leave(g_mcb.ctx, w, nullptr, 0, 0, 0, 0);
}

extern "C" {

void tureen_pal_set_module_callbacks(const tureen_pal_module_callbacks *cb) {
  g_mcb = cb ? *cb : tureen_pal_module_callbacks{};
}

tureen_status tureen_pal_dialog_file(tureen_window *w, const tureen_file_dialog *d, tureen_file_dialog_done done,
                                     void *ctx) {
  if (!tureen_gtk_known(w) || !d || !done) return TUREEN_INVALID_ARGUMENT;
  GtkFileChooserAction action = d->mode == TUREEN_DIALOG_SAVE          ? GTK_FILE_CHOOSER_ACTION_SAVE
                                : d->mode == TUREEN_DIALOG_OPEN_FOLDER ? GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER
                                                                       : GTK_FILE_CHOOSER_ACTION_OPEN;
  const char *title = d->title ? d->title : d->mode == TUREEN_DIALOG_SAVE ? "Save" : "Open";
  // Explicit labels give every dialog the same mnemonics (Alt+O, Alt+S).
  const char *accept = d->mode == TUREEN_DIALOG_SAVE          ? "_Save"
                       : d->mode == TUREEN_DIALOG_OPEN_FOLDER ? "_Select"
                                                              : "_Open";
  GtkFileChooserNative *n = gtk_file_chooser_native_new(title, GTK_WINDOW(w->win), action, accept, "_Cancel");
  GtkFileChooser *fc = GTK_FILE_CHOOSER(n);
  gtk_file_chooser_set_select_multiple(fc, d->multiple ? TRUE : FALSE);
  gtk_file_chooser_set_local_only(fc, TRUE);
  if (d->mode == TUREEN_DIALOG_SAVE) gtk_file_chooser_set_do_overwrite_confirmation(fc, TRUE);
  if (d->default_path) gtk_file_chooser_set_current_folder(fc, d->default_path);
  if (d->default_name && d->mode == TUREEN_DIALOG_SAVE) gtk_file_chooser_set_current_name(fc, d->default_name);
  for (const auto &filter : borrowed(d->filters, d->filter_count)) {
    GtkFileFilter *f = gtk_file_filter_new();
    gtk_file_filter_set_name(f, filter.name);
    for (const auto *extension : borrowed(filter.extensions, filter.count)) {
      std::string pat = std::string("*.") + extension;
      gtk_file_filter_add_pattern(f, pat.c_str());
    }
    gtk_file_chooser_add_filter(fc, f);  // takes ownership
  }
  auto state = std::make_unique<FileDialog>();
  state->native = Owned<GtkFileChooserNative, tureen_gobject_unref>(n);
  state->done = {done, ctx};
  FileDialog &fd = *state;
  Handle<FileDialog> id = ops<FileDialog>().start(std::move(state));
  if (!id.valid()) return TUREEN_ERROR;  // the table is full; the dialog was freed
  fd.pending.attach(w, [id] {
    std::unique_ptr<FileDialog> closing = ops<FileDialog>().take(id);
    if (!closing) return;
    closing->disconnect();
    closing->finish(TUREEN_ERROR, {});
    gtk_native_dialog_hide(GTK_NATIVE_DIALOG(closing->native.get()));
  });
  fd.response = g_signal_connect(n, "response", G_CALLBACK(on_file_response), id.to_context());
  gtk_native_dialog_set_modal(GTK_NATIVE_DIALOG(n), TRUE);
  gtk_native_dialog_show(GTK_NATIVE_DIALOG(n));
  return TUREEN_OK;
}

tureen_status tureen_pal_dialog_message(tureen_window *w, const char *title, const char *message,
                                        tureen_message_kind kind, int confirm, tureen_message_done done, void *ctx) {
  if (!tureen_gtk_known(w) || !message || !done) return TUREEN_INVALID_ARGUMENT;
  GtkMessageType t = kind == TUREEN_MESSAGE_ERROR     ? GTK_MESSAGE_ERROR
                     : kind == TUREEN_MESSAGE_WARNING ? GTK_MESSAGE_WARNING
                     : confirm                        ? GTK_MESSAGE_QUESTION
                                                      : GTK_MESSAGE_INFO;
  GtkWidget *dlg = gtk_message_dialog_new(GTK_WINDOW(w->win), GtkDialogFlags(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT), t,
                                          confirm ? GTK_BUTTONS_YES_NO : GTK_BUTTONS_OK, "%s", message);
  if (title) gtk_window_set_title(GTK_WINDOW(dlg), title);
  gtk_dialog_set_default_response(GTK_DIALOG(dlg), confirm ? GTK_RESPONSE_YES : GTK_RESPONSE_OK);
  auto state = std::make_unique<MessageDialog>();
  state->dialog = Owned<GtkWidget, tureen_gobject_unref>(GTK_WIDGET(g_object_ref(dlg)));
  state->done = {done, ctx};
  MessageDialog &md = *state;
  Handle<MessageDialog> id = ops<MessageDialog>().start(std::move(state));
  if (!id.valid()) {  // the table is full; our reference was dropped
    gtk_widget_destroy(dlg);
    return TUREEN_ERROR;
  }
  md.pending.attach(w, [id] {
    if (std::unique_ptr<MessageDialog> closing = ops<MessageDialog>().take(id)) closing->finish(TUREEN_ERROR, 0);
  });
  md.response = g_signal_connect(dlg, "response", G_CALLBACK(on_message_response), id.to_context());
  gtk_widget_show(dlg);
  return TUREEN_OK;
}

tureen_status tureen_pal_clipboard_read(tureen_clip_kind kind, tureen_clip_done done, void *ctx) {
  if (!done) return TUREEN_INVALID_ARGUMENT;
  GtkClipboard *cb = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
  auto state = std::make_unique<ClipRead>();
  state->done = {done, ctx};
  Handle<ClipRead> id = ops<ClipRead>().start(std::move(state));
  if (!id.valid()) return TUREEN_ERROR;
  if (kind == TUREEN_CLIP_TEXT) {
    gtk_clipboard_request_text(
        cb,
        [](GtkClipboard *, const gchar *text, gpointer p) {
          std::unique_ptr<ClipRead> cr = ops<ClipRead>().take(Handle<ClipRead>::from_context(p));
          if (!cr) return;
          const std::string_view value(text ? text : "");
          cr->done(TUREEN_OK, tureen::safety::pal_data(value), value.size());
        },
        id.to_context());
    return TUREEN_OK;
  }
  GdkAtom target = gdk_atom_intern_static_string(kind == TUREEN_CLIP_HTML ? "text/html" : "image/png");
  gtk_clipboard_request_contents(
      cb, target,
      [](GtkClipboard *, GtkSelectionData *sel, gpointer p) {
        std::unique_ptr<ClipRead> cr = ops<ClipRead>().take(Handle<ClipRead>::from_context(p));
        if (!cr) return;
        gint len = sel ? gtk_selection_data_get_length(sel) : -1;
        const guchar *d = sel ? gtk_selection_data_get_data(sel) : nullptr;
        if (len <= 0 || !d) return cr->done(TUREEN_OK, tureen::safety::pal_data(""), size_t{0});
        cr->done(TUREEN_OK, d, static_cast<size_t>(len));
      },
      id.to_context());
  return TUREEN_OK;
}

tureen_status tureen_pal_clipboard_write(tureen_clip_kind kind, const uint8_t *data, size_t len, const char *alt) {
  if (!data && len) return TUREEN_INVALID_ARGUMENT;
  if (len > (64u << 20)) return TUREEN_INVALID_ARGUMENT;
  GtkClipboard *cb = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
  if (kind == TUREEN_CLIP_TEXT) {
    std::string s(tureen::safety::pal_bytes(data, len));
    gtk_clipboard_set_text(cb, s.c_str(), static_cast<gint>(s.size()));
    gtk_clipboard_store(cb);
    return TUREEN_OK;
  }
  auto cd = std::make_unique<ClipData>(
      ClipData{std::string(tureen::safety::pal_bytes(data, len)), alt ? alt : "", kind});
  GtkTargetList *tl = gtk_target_list_new(nullptr, 0);
  if (kind == TUREEN_CLIP_HTML) {
    gtk_target_list_add(tl, gdk_atom_intern_static_string("text/html"), 0, 0);
    gtk_target_list_add_text_targets(tl, 1);
  } else {
    gtk_target_list_add(tl, gdk_atom_intern_static_string("image/png"), 0, 0);
  }
  gint n = 0;
  GtkTargetEntry *targets = gtk_target_table_new_from_list(tl, &n);
  gboolean ok = gtk_clipboard_set_with_data(cb, targets, static_cast<guint>(n), clip_get, clip_clear, cd.get());
  gtk_target_table_free(targets, n);
  gtk_target_list_unref(tl);
  if (!ok) return TUREEN_ERROR;     // GTK did not take the data; cd frees it
  static_cast<void>(cd.release());  // GTK owns it now and frees it in clip_clear
  return TUREEN_OK;
}

tureen_status tureen_pal_open_uri(const char *uri) {
  if (!uri || !*uri) return TUREEN_INVALID_ARGUMENT;
  GError *err = nullptr;
  if (!g_app_info_launch_default_for_uri(uri, nullptr, &err)) {
    if (err) g_error_free(err);
    return TUREEN_ERROR;
  }
  return TUREEN_OK;
}

// Desktop entries and executable files start programs; shell.open with a
// path opens documents and folders only, like the macOS PAL.
static bool launches_program(const char *path) {
  struct stat st {};
  if (::stat(path, &st) != 0) return true;
  if (S_ISREG(st.st_mode) && (st.st_mode & (S_IXUSR | S_IXGRP | S_IXOTH))) return true;
  std::string p(path);
  return p.size() >= 8 && p.compare(p.size() - 8, 8, ".desktop") == 0;
}

tureen_status tureen_pal_open_path(const char *path) {
  if (!path || !*path || !g_path_is_absolute(path)) return TUREEN_INVALID_ARGUMENT;
  if (launches_program(path)) return TUREEN_INVALID_ARGUMENT;
  gchar *uri = g_filename_to_uri(path, nullptr, nullptr);
  if (!uri) return TUREEN_INVALID_ARGUMENT;
  GError *err = nullptr;
  gboolean ok = g_app_info_launch_default_for_uri(uri, nullptr, &err);
  g_free(uri);
  if (err) g_error_free(err);
  return ok ? TUREEN_OK : TUREEN_ERROR;
}

// org.freedesktop.FileManager1.ShowItems selects the item in the file
// manager. Without an owner, open the containing folder instead.
static bool show_items(const char *uri) {
  GDBusConnection *bus = session_bus();
  if (!bus) return false;
  GVariantBuilder b;
  g_variant_builder_init(&b, G_VARIANT_TYPE("as"));
  g_variant_builder_add(&b, "s", uri);
  GVariant *r = g_dbus_connection_call_sync(
      bus, "org.freedesktop.FileManager1", "/org/freedesktop/FileManager1", "org.freedesktop.FileManager1",
      "ShowItems", g_variant_new("(ass)", &b, ""), nullptr, G_DBUS_CALL_FLAGS_NO_AUTO_START, 2000, nullptr, nullptr);
  if (!r) return false;
  g_variant_unref(r);
  return true;
}

tureen_status tureen_pal_reveal_path(const char *path) {
  if (!path || !*path || !g_path_is_absolute(path)) return TUREEN_INVALID_ARGUMENT;
  struct stat st {};
  if (::stat(path, &st) != 0) return TUREEN_ERROR;
  gchar *uri = g_filename_to_uri(path, nullptr, nullptr);
  if (!uri) return TUREEN_INVALID_ARGUMENT;
  bool shown = show_items(uri);
  g_free(uri);
  if (shown) return TUREEN_OK;
  gchar *dir = g_path_get_dirname(path);
  gchar *dir_uri = g_filename_to_uri(dir, nullptr, nullptr);
  g_free(dir);
  if (!dir_uri) return TUREEN_ERROR;
  GError *err = nullptr;
  gboolean ok = g_app_info_launch_default_for_uri(dir_uri, nullptr, &err);
  g_free(dir_uri);
  if (err) g_error_free(err);
  return ok ? TUREEN_OK : TUREEN_ERROR;
}

tureen_status tureen_pal_accent_color(char *, size_t) {
  // GTK3 and WebKitGTK expose no theme-independent accent color; libadwaita
  // is not linked. The runtime reports null.
  return TUREEN_UNSUPPORTED;
}

int tureen_pal_notification_state(void) {
  return name_has_owner("org.freedesktop.Notifications") ? 1 : -1;
}

tureen_status tureen_pal_notification_show(const char *title, const char *body, uint64_t *id) {
  if (!title || !id) return TUREEN_INVALID_ARGUMENT;
  GDBusConnection *bus = session_bus();
  if (!bus || !name_has_owner("org.freedesktop.Notifications")) return TUREEN_UNSUPPORTED;
  if (!g_note_signal)
    g_note_signal = g_dbus_connection_signal_subscribe(bus, nullptr, "org.freedesktop.Notifications", "ActionInvoked",
                                                       "/org/freedesktop/Notifications", nullptr,
                                                       G_DBUS_SIGNAL_FLAGS_NONE, on_note_action, nullptr, nullptr);
  uint64_t ours = g_next_note++;
  *id = ours;
  std::array<const gchar *, 3> actions{"default", "Open", nullptr};
  GVariantBuilder hints;
  g_variant_builder_init(&hints, G_VARIANT_TYPE("a{sv}"));
  g_dbus_connection_call(
      bus, "org.freedesktop.Notifications", "/org/freedesktop/Notifications", "org.freedesktop.Notifications",
      "Notify",
      g_variant_new("(susss^as@a{sv}i)", g_get_application_name() ? g_get_application_name() : "Tureen", 0u, "",
                    title, body ? body : "", actions.data(), g_variant_builder_end(&hints), -1),
      G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE, 5000, nullptr,
      [](GObject *src, GAsyncResult *res, gpointer p) {
        GVariant *r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, nullptr);
        if (!r) return;
        guint32 server = 0;
        g_variant_get(r, "(u)", &server);
        g_variant_unref(r);
        if (g_note_ids.size() >= 1024) g_note_ids.erase(g_note_ids.begin());
        g_note_ids[server] = NoteTag::from_context(p).value();
      },
      NoteTag::from_value(ours).to_context());
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_menu(tureen_window *w, const tureen_menu_item *items, size_t count) {
  if (!tureen_gtk_known(w) || (!items && count)) return TUREEN_INVALID_ARGUMENT;
  if (w->menubar) {
    gtk_widget_destroy(w->menubar);
    w->menubar = nullptr;
  }
  if (w->accel) {
    gtk_window_remove_accel_group(GTK_WINDOW(w->win), w->accel);
    g_object_unref(w->accel);
    w->accel = nullptr;
  }
  if (count == 0) return TUREEN_OK;
  w->accel = gtk_accel_group_new();
  gtk_window_add_accel_group(GTK_WINDOW(w->win), w->accel);
  w->menubar = gtk_menu_bar_new();
  fill_menu(GTK_MENU_SHELL(w->menubar), items, count, w->self, w->accel, {});
  gtk_box_pack_start(GTK_BOX(w->box), w->menubar, FALSE, FALSE, 0);
  gtk_widget_show(w->menubar);
  return TUREEN_OK;
}

tureen_status tureen_pal_window_popup_menu(tureen_window *w, const tureen_menu_item *items, size_t count,
                                           tureen_popup_done done, void *ctx) {
  if (!tureen_gtk_known(w) || !items || !count || !done) return TUREEN_INVALID_ARGUMENT;
  auto state = std::make_unique<Popup>();
  GtkWidget *menu = gtk_menu_new();
  g_object_ref_sink(menu);
  state->menu = Owned<GtkWidget, tureen_gobject_unref>(menu);
  state->done = {done, ctx};
  Popup &p = *state;
  Handle<Popup> id = ops<Popup>().start(std::move(state));
  if (!id.valid()) return TUREEN_ERROR;  // the table is full; dropping our reference freed the menu
  fill_menu(GTK_MENU_SHELL(menu), items, count, w->self, nullptr, id);
  gtk_menu_attach_to_widget(GTK_MENU(menu), GTK_WIDGET(w->view.get()), nullptr);
  p.pending.attach(w, [id] { popup_dispose(ops<Popup>().take(id), TUREEN_ERROR); });
  // An item's "activate" runs after the menu's "deactivate": finish from idle.
  p.deactivate = g_signal_connect(menu, "deactivate", G_CALLBACK(+[](GtkMenuShell *, gpointer data) {
                                    Popup *popup = ops<Popup>().from_context(data);
                                    if (!popup || popup->idle) return;
                                    popup->idle = g_idle_add(
                                        [](gpointer c) -> gboolean {
                                          std::unique_ptr<Popup> done_popup =
                                              ops<Popup>().take(Handle<Popup>::from_context(c));
                                          if (!done_popup) return G_SOURCE_REMOVE;
                                          done_popup->idle = 0;  // this source ends by returning
                                          popup_dispose(std::move(done_popup), TUREEN_OK);
                                          return G_SOURCE_REMOVE;
                                        },
                                        data);
                                  }),
                                  id.to_context());
  GdkWindow *gw = gtk_widget_get_window(GTK_WIDGET(w->view.get()));
  GdkSeat *seat = gdk_display_get_default_seat(gdk_display_get_default());
  gint x = 0, y = 0;
  if (gw && seat) gdk_window_get_device_position(gw, gdk_seat_get_pointer(seat), &x, &y, nullptr);
  GdkRectangle rect{x, y, 1, 1};
  gtk_widget_show_all(menu);
  if (gw) gtk_menu_popup_at_rect(GTK_MENU(menu), gw, &rect, GDK_GRAVITY_NORTH_WEST, GDK_GRAVITY_NORTH_WEST, nullptr);
  if (!gw || !gtk_widget_get_visible(menu)) {
    popup_dispose(ops<Popup>().take(id), TUREEN_ERROR);
    return TUREEN_OK;  // done already ran with the error
  }
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_drop(tureen_window *w, int enabled) {
  if (!tureen_gtk_known(w)) return TUREEN_INVALID_ARGUMENT;
  w->drop_enabled = enabled != 0;
  if (!w->drop_enabled) w->drag_inside = false;
  return TUREEN_OK;
}

tureen_status tureen_pal_tray_set(const char *tooltip, const uint8_t *png, size_t png_len,
                                  const tureen_menu_item *items, size_t count) {
  GDBusConnection *bus = session_bus();
  if (!bus || !name_has_owner("org.kde.StatusNotifierWatcher")) return TUREEN_UNSUPPORTED;
  bool fresh = !g_tray;
  if (fresh) g_tray = std::make_unique<Tray>();
  g_tray->tooltip = tooltip ? tooltip : "";
  if (png && png_len) {
    GInputStream *in = g_memory_input_stream_new_from_data(png, static_cast<gssize>(png_len), nullptr);
    GdkPixbuf *pb = gdk_pixbuf_new_from_stream(in, nullptr, nullptr);
    g_object_unref(in);
    if (!pb) {
      if (fresh) g_tray.reset();
      return TUREEN_INVALID_ARGUMENT;
    }
    GdkPixbuf *rgba = gdk_pixbuf_add_alpha(pb, FALSE, 0, 0, 0);
    g_object_unref(pb);
    if (!rgba) {
      if (fresh) g_tray.reset();
      return TUREEN_INVALID_ARGUMENT;
    }
    int wd = gdk_pixbuf_get_width(rgba), ht = gdk_pixbuf_get_height(rgba), stride = gdk_pixbuf_get_rowstride(rgba);
    const guchar *px = gdk_pixbuf_read_pixels(rgba);
    if (wd <= 0 || ht <= 0 || stride <= 0 ||
        !tureen::gtk::tray_pixels(borrowed(px, gdk_pixbuf_get_byte_length(rgba)), static_cast<size_t>(wd),
                                  static_cast<size_t>(ht), static_cast<size_t>(stride), g_tray->argb)) {
      g_object_unref(rgba);
      if (fresh) g_tray.reset();
      return TUREEN_INVALID_ARGUMENT;
    }
    g_tray->width = wd;
    g_tray->height = ht;
    g_object_unref(rgba);
  }
  g_tray->items.clear();
  g_tray->items.push_back(TrayItem{});
  add_tray_items(items, count, 0);
  g_tray->revision++;
  if (fresh) {
    static GDBusNodeInfo *item_info = g_dbus_node_info_new_for_xml(kItemXml, nullptr);
    static GDBusNodeInfo *menu_info = g_dbus_node_info_new_for_xml(kMenuXml, nullptr);
    static const GDBusInterfaceVTable item_vt = {item_method, item_prop, nullptr, {}};
    static const GDBusInterfaceVTable menu_vt = {menu_method, menu_prop, nullptr, {}};
    auto *item_iface = g_dbus_node_info_lookup_interface(item_info, "org.kde.StatusNotifierItem");
    auto *menu_iface = g_dbus_node_info_lookup_interface(menu_info, "com.canonical.dbusmenu");
    g_tray->item_reg = g_dbus_connection_register_object(bus, "/StatusNotifierItem", item_iface,
                                                         &item_vt, nullptr, nullptr, nullptr);
    g_tray->menu_reg = g_dbus_connection_register_object(bus, "/MenuBar", menu_iface, &menu_vt, nullptr, nullptr, nullptr);
    g_tray->bus_name = "org.kde.StatusNotifierItem-" + std::to_string(getpid()) + "-1";
    g_tray->owner = g_bus_own_name_on_connection(bus, g_tray->bus_name.c_str(), G_BUS_NAME_OWNER_FLAGS_NONE, nullptr,
                                                 nullptr, nullptr, nullptr);
    // The watcher may call back before the name is ours; it retries on
    // NameOwnerChanged in common hosts, and registration is sent after the
    // request is queued.
    register_with_watcher();
  } else {
    emit_tray("/StatusNotifierItem", "org.kde.StatusNotifierItem", "NewIcon", nullptr);
    emit_tray("/StatusNotifierItem", "org.kde.StatusNotifierItem", "NewToolTip", nullptr);
    emit_tray("/MenuBar", "com.canonical.dbusmenu", "LayoutUpdated", g_variant_new("(ui)", g_tray->revision, 0));
  }
  return TUREEN_OK;
}

int tureen_pal_single_instance(const char *app_id, const char *const *urls, size_t count, tureen_open_urls_fn fn,
                               void *ctx) {
  if (!app_id || *app_id == ':' || !g_dbus_is_name(app_id) || (count && !urls)) return -1;
  GDBusConnection *bus = session_bus();
  if (!bus) return -1;
  // The object exists before the name, so no Open call finds it missing.
  static GDBusNodeInfo *info = g_dbus_node_info_new_for_xml(kSingleXml, nullptr);
  static const GDBusInterfaceVTable vt = {single_method, nullptr, nullptr, {}};
  g_single = {fn, ctx};
  auto *iface = g_dbus_node_info_lookup_interface(info, "dev.tureen.SingleInstance1");
  guint reg = g_dbus_connection_register_object(bus, kSinglePath, iface, &vt, nullptr, nullptr, nullptr);
  if (!reg) return -1;
  GVariant *r = g_dbus_connection_call_sync(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                                            "org.freedesktop.DBus", "RequestName",
                                            g_variant_new("(su)", app_id, 4u /* DO_NOT_QUEUE */),
                                            G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, nullptr);
  guint32 code = 0;
  if (r) {
    g_variant_get(r, "(u)", &code);
    g_variant_unref(r);
  }
  if (code == 1 || code == 4) return 0;  // primary owner, or already the owner
  g_dbus_connection_unregister_object(bus, reg);
  g_single = {};
  if (code != 3) return -1;  // EXISTS: another instance owns the name
  GVariantBuilder b;
  g_variant_builder_init(&b, G_VARIANT_TYPE("as"));
  for (const char *url : borrowed(urls, count < 16 ? count : 16))
    if (url && g_utf8_validate(url, -1, nullptr)) g_variant_builder_add(&b, "s", url);
  GVariant *f = g_dbus_connection_call_sync(bus, app_id, kSinglePath, "dev.tureen.SingleInstance1", "Open",
                                            g_variant_new("(as)", &b), nullptr, G_DBUS_CALL_FLAGS_NONE, 5000,
                                            nullptr, nullptr);
  if (!f) return -1;  // the running instance did not answer: run separately
  g_variant_unref(f);
  return 1;
}

tureen_status tureen_pal_tray_remove(void) {
  if (!g_tray) return TUREEN_OK;
  GDBusConnection *bus = session_bus();
  if (bus) {
    if (g_tray->item_reg) g_dbus_connection_unregister_object(bus, g_tray->item_reg);
    if (g_tray->menu_reg) g_dbus_connection_unregister_object(bus, g_tray->menu_reg);
  }
  if (g_tray->owner) g_bus_unown_name(g_tray->owner);
  g_tray.reset();
  return TUREEN_OK;
}

uint64_t tureen_pal_http_request(const tureen_http_request *r, tureen_http_done done, void *ctx) {
  if (!r || !r->url || !r->method || !done) return 0;
  SoupMessage *msg = soup_message_new(r->method, r->url);
  if (!msg) return 0;
  soup_message_add_flags(msg, SOUP_MESSAGE_NO_REDIRECT);
  SoupMessageHeaders *hdrs = soup_message_get_request_headers(msg);
  std::string all = r->headers ? r->headers : "";
  for (size_t pos = 0; pos < all.size();) {
    size_t end = all.find('\n', pos);
    if (end == std::string::npos) end = all.size();
    std::string line = all.substr(pos, end - pos);
    pos = end + 1;
    size_t c = line.find(": ");
    if (c != std::string::npos) soup_message_headers_append(hdrs, line.substr(0, c).c_str(), line.substr(c + 2).c_str());
  }
  if (r->body_len) {
    GBytes *b = g_bytes_new(r->body, r->body_len);
    const char *ct = soup_message_headers_get_content_type(hdrs, nullptr);
    soup_message_set_request_body_from_bytes(msg, ct ? nullptr : "text/plain;charset=utf-8", b);
    g_bytes_unref(b);
  }
  auto state = std::make_unique<Http>();
  state->abi_handle = g_next_http++;
  state->msg = Owned<SoupMessage, tureen_gobject_unref>(msg);
  state->cancel = Owned<GCancellable, tureen_gobject_unref>(g_cancellable_new());
  state->max_bytes = r->max_bytes;
  state->done = {done, ctx};
  Http &h = *state;
  HttpId id = ops<Http>().start(std::move(state));
  if (!id.valid()) return 0;  // the table is full; the message was freed and done is not called
  g_http[h.abi_handle] = id;
  if (r->timeout_ms) h.timer = g_timeout_add(r->timeout_ms, on_http_timeout, id.to_context());
  soup_session_send_async(http_session(), msg, G_PRIORITY_DEFAULT, h.cancel.get(), on_http_sent, id.to_context());
  return h.abi_handle;
}

void tureen_pal_http_cancel(uint64_t handle) {
  auto it = g_http.find(handle);
  if (it == g_http.end()) return;
  if (Http *h = ops<Http>().get(it->second)) g_cancellable_cancel(h->cancel.get());
}

}  // extern "C"
