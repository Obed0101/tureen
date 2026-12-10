// shell module (std tier): open a URI with the default handler. Not
// exercised by the functional test. Mirrors ../zig/mod_shell.zig.
#include <gio/gio.h>

#include "api.h"

namespace {
const tureen_api *A;
using tureen::CStr;

void ping(const uint8_t *, size_t, tureen_reply *r) { tureen::reply(A, r, true, "shell"); }

void open(const uint8_t *arg, size_t len, tureen_reply *r) {
  CStr target(tureen::view(arg, len));
  GError *err = nullptr;
  // Absolute paths become file:// URIs; anything else must already be a URI.
  gchar *owned = nullptr;
  if (len > 0 && arg[0] == '/') {
    owned = g_filename_to_uri(target.get(), nullptr, &err);
    if (!owned) return tureen::reply_error(A, r, err);
  }
  gboolean ok = g_app_info_launch_default_for_uri(owned ? owned : target.get(), nullptr, &err);
  g_free(owned);
  if (!ok) return tureen::reply_error(A, r, err);
  tureen::reply(A, r, true, "");
}

void init(const tureen_api *a) {
  A = a;
  a->register_op("shell.ping", &ping);
  a->register_op("shell.open", &open);
}
}  // namespace

TUREEN_MODULE(shell)
