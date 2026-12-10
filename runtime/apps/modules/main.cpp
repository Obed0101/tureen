// modules: self-test of the Phase 3 core modules and policy engine in a
// real WebView. Everything it calls is defined in runtime/ops and granted
// (or not) by tureen.json.
#include "app.h"

int main() {
  tureen::Runtime rt;
  tureen::WindowOptions opts;
  return app::run(rt, opts);
}
