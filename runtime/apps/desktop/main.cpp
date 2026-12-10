// Phase 6 self-test: the standard and optional modules against the real
// platform services (run by runtime/ci/gui_session.py on Linux).
#include "app.h"

int main(int argc, char **argv) {
  app::g_argc = argc;
  app::g_argv = argv;
  tureen::Runtime rt;
  tureen::WindowOptions opts;
  return app::run(rt, opts, 240000);
}
