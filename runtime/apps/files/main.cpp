// Phase 6 reference app "files" (see tureen.json and web/).
#include "app.h"

int main(int argc, char **argv) {
  app::g_argc = argc;
  app::g_argv = argv;
  tureen::Runtime rt;
  tureen::WindowOptions opts;
  return app::run(rt, opts, 180000);
}
