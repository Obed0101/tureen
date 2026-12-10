// process module (opt tier): run a command line and capture stdout. A real
// module would enforce an allowlist; omitted in this experiment. Mirrors
// ../zig/mod_process.zig.
#include <glib.h>

#include "api.h"

namespace {
const tureen_api *A;

void ping(const uint8_t *, size_t, tureen_reply *r) { tureen::reply(A, r, true, "process"); }

void run(const uint8_t *arg, size_t len, tureen_reply *r) {
  tureen::CStr cmd(tureen::view(arg, len));
  gchar *out = nullptr, *errout = nullptr;
  gint status = 0;
  GError *err = nullptr;
  if (!g_spawn_command_line_sync(cmd.get(), &out, &errout, &status, &err)) return tureen::reply_error(A, r, err);
  tureen::reply(A, r, status == 0, out ? out : "");
  g_free(out);
  g_free(errout);
}

void init(const tureen_api *a) {
  A = a;
  a->register_op("process.ping", &ping);
  a->register_op("process.run", &run);
}
}  // namespace

TUREEN_MODULE(process)
