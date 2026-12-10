// Shared with the fake-PAL test. Only the dev executable instantiates the
// branch that admits an HTTP origin; a release manifest cannot enable it.
#pragma once
#include "app.h"

namespace tureen::ios {
template <bool Development>
bool launch(Runtime &rt, std::string_view manifest, AssetLookup assets, const std::string &dev_origin = {}) {
  auto m = app::configure(rt, manifest);
  if (!m || m->windows.size() > 1) return false;
  rt.set_dev_mode(Development);
  WindowOptions w;
  const WindowSpec main = m->windows.empty() ? WindowSpec{} : m->windows.front();
  w.label = main.label;
  w.title = main.title.empty() ? m->app.name : main.title;
  if constexpr (Development) {
    if (!rt.set_dev_origin(dev_origin)) return false;
    w.url = dev_origin + main.url;
    w.devtools = true;
  } else {
    w.url = "tureen://app" + main.url;
  }
  rt.set_assets(std::move(assets));
  return rt.init() == TUREEN_OK && rt.open_window(w).has_value();
}
}  // namespace tureen::ios
