// Shared scaffolding for the sample apps: embedded assets, the embedded
// tureen.json (policy, windows, CSP), the core modules and the self-test
// mode used by CI (TUREEN_SELFTEST=1).
#pragma once
#include <cstdio>
#include <cstdlib>
#include <string>

#include "core_modules.h"
#if defined(TUREEN_STD_MODULES)
#include "std_modules.h"
#endif
#include "manifest.h"
#include "runtime.h"
#include "safety/unsafe.h"

struct tureen_embedded_asset {
  const char *path;
  const unsigned char *data;
  size_t len;
};
extern "C" const tureen_embedded_asset tureen_app_assets[];
extern "C" const unsigned char tureen_app_manifest[];
extern "C" const size_t tureen_app_manifest_len;

namespace app {

inline void use_embedded_assets(tureen::Runtime &rt) {
  rt.set_assets([](std::string_view path) -> std::optional<tureen::AssetFile> {
    // SAFETY: embed.cmake emits a null-path sentinel and static byte arrays
    // of the recorded lengths. The views never outlive that storage.
    TUREEN_UNSAFE_BEGIN("generated embedded asset table");
    for (const tureen_embedded_asset *a = tureen_app_assets; a->path; a++)
      if (path == a->path) return tureen::AssetFile{{reinterpret_cast<const char *>(a->data), a->len}, {}};
    TUREEN_UNSAFE_END();
    return std::nullopt;
  });
}

inline bool env_flag(const char *name) {
  const char *v = std::getenv(name);
  return v && *v && std::string(v) != "0";
}

#ifndef TUREEN_RUNTIME_PROFILE
#define TUREEN_RUNTIME_PROFILE "minimal"
#endif

// Command-line arguments, for deep links (set by main before run).
inline int g_argc = 0;
inline char **g_argv = nullptr;
// Set when another instance of the app received this launch's deep links.
inline bool g_forwarded = false;
// Only the generic pack loader implements first-start update selection.
inline bool g_packaged = false;

// Loads the embedded tureen.json: capabilities with the scope variables of
// this user, the CSP and the core modules. TUREEN_DEV=1 puts the decision
// trace into permission errors.
inline std::optional<tureen::Manifest> configure(tureen::Runtime &rt, std::string_view manifest_text,
                                                 std::string_view plugin_registry = {},
                                                 std::string_view plugin_base_dir = {}) {
  std::string error;
  auto m = tureen::parse_manifest(manifest_text, error);
  if (!m) {
    std::fprintf(stderr, "tureen: tureen.json: %s\n", error.c_str());
    return std::nullopt;
  }
  tureen::AppDirs dirs = tureen::resolve_app_dirs(m->app.id);
  tureen::policy::Policy p;
  p.capabilities = m->capabilities;
  p.variables = tureen::scope_variables(dirs);
#if defined(_WIN32) || defined(__APPLE__)
  p.case_insensitive_paths = true;
#endif
  rt.set_policy(std::move(p));
  rt.set_app_info(m->app.id, m->app.version, dirs.app_data, dirs.resource);
  rt.set_dev_mode(env_flag("TUREEN_DEV"));
  if (m->csp) rt.set_csp(*m->csp);
  if (!plugin_registry.empty()) {
    std::string perr = rt.configure_plugins(std::string(plugin_registry), std::string(plugin_base_dir));
    if (!perr.empty()) {
      std::fprintf(stderr, "tureen: plugins: %s\n", perr.c_str());
      return std::nullopt;
    }
  } else if (m->has_plugins) {
    std::fprintf(stderr, "tureen: plugins: this app payload has no resolved plugin registry (build it with `tureen build`)\n");
    return std::nullopt;
  }
  tureen::register_core_modules(rt, m->app, dirs);
#if defined(TUREEN_STD_MODULES)
  auto config = tureen::parse_module_config(m->modules, error);
  if (!config) {
    std::fprintf(stderr, "tureen: tureen.json: modules: %s\n", error.c_str());
    return std::nullopt;
  }
  // The modules keep a reference: one context per process.
  static tureen::StdContext ctx;
  ctx.app = m->app;
  ctx.dirs = dirs;
  ctx.config = std::move(*config);
  ctx.deeplinks = tureen::deeplinks_from_args(g_argc, g_argv, ctx.config);
  // The updater works on the executable's directory. In a macOS bundle the
  // resource directory is Contents/Resources and the executable sits in
  // Contents/MacOS.
  if (g_packaged) {
    ctx.app_dir = dirs.resource;
#if defined(__APPLE__)
    const std::string res = "/Contents/Resources";
    if (ctx.app_dir.size() > res.size() && ctx.app_dir.compare(ctx.app_dir.size() - res.size(), res.size(), res) == 0)
      ctx.app_dir = ctx.app_dir.substr(0, ctx.app_dir.size() - res.size()) + "/Contents/MacOS";
#endif
  }
  tureen::register_std_modules(rt, ctx, tureen::parse_profile(TUREEN_RUNTIME_PROFILE));
  if (tureen::claim_single_instance(rt, ctx)) {
    g_forwarded = true;
    return std::nullopt;
  }
#else
  // Minimal profile: no Phase 6 module is linked, so settings for them
  // cannot be honoured (ADR 0010).
  if (!m->modules.is_null()) {
    std::fprintf(stderr, "tureen: tureen.json: modules: this runtime has the minimal profile (no module settings)\n");
    return std::nullopt;
  }
#endif
  return m;
}

inline bool selftest() {
  const char *v = std::getenv("TUREEN_SELFTEST");
  return v && *v && std::string(v) != "0";
}

// Copies the window chrome and state fields of a tureen.json entry to the
// options the runtime opens the window with.
inline void apply_window_spec(const tureen::WindowSpec &w, tureen::WindowOptions &o) {
  o.label = w.label;
  o.width = w.width;
  o.height = w.height;
  o.visible = w.visible;
  o.min_width = w.min_width;
  o.min_height = w.min_height;
  o.center = w.center;
  o.background_color = w.background_color;
  o.title_bar_style = w.title_bar_style;
  o.hidden_title = w.hidden_title;
  o.theme = w.theme;
  o.state = w.state;
  o.prevent_overflow = w.prevent_overflow;
  o.has_traffic_light_position = w.has_traffic_light_position;
  o.traffic_light_x = w.traffic_light_x;
  o.traffic_light_y = w.traffic_light_y;
  o.from_manifest = true;
}

// Opens the windows of tureen.json (the first one gets `opts`, hidden ones
// open hidden) and runs. In self-test mode the page runs its
// checks, reports them through test.report and the process exits with 0
// (all passed), 1 (a check failed) or 3 (watchdog). The caller has set the
// asset lookup.
inline int run_manifest(tureen::Runtime &rt, tureen::WindowOptions opts, std::string_view manifest_text,
                        uint32_t watchdog_ms = 120000, std::string_view plugin_registry = {},
                        std::string_view plugin_base_dir = {}) {
  auto manifest = configure(rt, manifest_text, plugin_registry, plugin_base_dir);
  if (!manifest) return g_forwarded ? 0 : 2;
  if (!manifest->windows.empty()) {
    const tureen::WindowSpec &w = manifest->windows.front();
    apply_window_spec(w, opts);
    if (!w.title.empty()) opts.title = w.title;
    opts.url = "tureen://app" + w.url;
  }
  bool test = selftest();
  if (test) rt.set_dev_mode(true);
  if (test) {
    opts.url += "?selftest=1";
    rt.register_op("test.report", {}, [&rt](tureen::Request &r) {
      const tureen::json::Value *ok = r.args.get("ok");
      bool passed = ok && ok->is_bool() && ok->as_bool();
      std::printf("SELFTEST %s\n", tureen::json::write(r.args).c_str());
      std::fflush(stdout);
      r.responder.respond(tureen::Result::ok());
      rt.quit(passed ? 0 : 1);
    });
    rt.register_op("test.log", {}, [](tureen::Request &r) {
      std::printf("LOG %s\n", tureen::json::write(r.args).c_str());
      std::fflush(stdout);
      r.responder.respond(tureen::Result::ok());
    });
  }
  if (rt.init() != TUREEN_OK) {
    std::fprintf(stderr, "tureen: platform init failed\n");
    return 2;
  }
  if (!rt.open_window(opts)) {
    std::fprintf(stderr, "tureen: cannot open window\n");
    return 2;
  }
  for (size_t i = 1; i < manifest->windows.size(); i++) {
    const tureen::WindowSpec &w = manifest->windows[i];
    tureen::WindowOptions o;
    apply_window_spec(w, o);
    o.title = w.title.empty() ? manifest->app.name : w.title;
    o.url = "tureen://app" + w.url;
    o.devtools = opts.devtools;
    if (!rt.open_window(o)) {
      std::fprintf(stderr, "tureen: cannot open window \"%s\"\n", w.label.c_str());
      return 2;
    }
  }
  if (const char *w = std::getenv("TUREEN_WATCHDOG_MS")) watchdog_ms = static_cast<uint32_t>(std::atoi(w));
  if (test) {
    tureen_pal_timer_start(
        watchdog_ms,
        [](void *p) {
          std::printf("SELFTEST {\"ok\":false,\"error\":\"watchdog\"}\n");
          std::fflush(stdout);
          static_cast<tureen::Runtime *>(p)->quit(3);
        },
        &rt);
  }
  return rt.run();
}

// The sample apps: assets and tureen.json embedded at build time.
inline int run(tureen::Runtime &rt, tureen::WindowOptions opts, uint32_t watchdog_ms = 120000,
               std::string_view plugin_registry = {}, std::string_view plugin_base_dir = {}) {
  use_embedded_assets(rt);
  return run_manifest(
      rt, opts,
      std::string_view(reinterpret_cast<const char *>(tureen_app_manifest), tureen_app_manifest_len), watchdog_ms,
      plugin_registry, plugin_base_dir);
}

}  // namespace app
