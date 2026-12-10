// notification module (std tier): freedesktop Notify over D-Bus with GIO.
// Not exercised by the functional test (no session bus on the builder).
// Mirrors ../zig/mod_notification.zig.
#include <gio/gio.h>

#include <string>

#include "api.h"

namespace {
const tureen_api *A;
using tureen::CStr;

void ping(const uint8_t *, size_t, tureen_reply *r) { tureen::reply(A, r, true, "notification"); }

// arg: "title\nbody"
void show(const uint8_t *arg, size_t len, tureen_reply *r) {
  std::string_view a, b;
  if (!tureen::split2(tureen::view(arg, len), a, b)) return tureen::reply(A, r, false, "invalid_args");
  CStr title(a), body(b);
  GError *err = nullptr;
  GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &err);
  if (!bus) return tureen::reply_error(A, r, err);
  const gchar *no_actions[] = {nullptr};
  GVariant *res = g_dbus_connection_call_sync(
      bus, "org.freedesktop.Notifications", "/org/freedesktop/Notifications", "org.freedesktop.Notifications",
      "Notify",
      g_variant_new("(susss^as@a{sv}i)", "tureen-e4", 0u, "", title.get(), body.get(), no_actions,
                    g_variant_new_array(G_VARIANT_TYPE("{sv}"), nullptr, 0), -1),
      G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE, 5000, nullptr, &err);
  g_object_unref(bus);
  if (!res) return tureen::reply_error(A, r, err);
  guint32 id = 0;
  g_variant_get(res, "(u)", &id);
  g_variant_unref(res);
  tureen::reply(A, r, true, std::to_string(id));
}

void init(const tureen_api *a) {
  A = a;
  a->register_op("notification.ping", &ping);
  a->register_op("notification.show", &show);
}
}  // namespace

TUREEN_MODULE(notification)
