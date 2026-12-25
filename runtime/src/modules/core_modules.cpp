// Core modules: app, window, event, path and os.
#include "core_modules.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>

#include "ops.h"
#include "tureen/pal_modules.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/utsname.h>
#endif

namespace tureen {

namespace {

json::Value window_json(const WindowInfo &i) {
  json::Value o = json::Value::object();
  o.set("label", json::Value::string(i.label));
  o.set("title", json::Value::string(i.title));
  o.set("width", json::Value::number(i.width));
  o.set("height", json::Value::number(i.height));
  o.set("visible", json::Value::boolean(i.visible));
  o.set("fullscreen", json::Value::boolean(i.fullscreen));
  o.set("maximized", json::Value::boolean(i.maximized));
  return o;
}

std::string os_version() {
#if defined(_WIN32)
  // RtlGetVersion is not affected by manifest-based version lies.
  using Fn = LONG(WINAPI *)(OSVERSIONINFOW *);
  HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  auto fn = ntdll ? reinterpret_cast<Fn>(reinterpret_cast<void *>(GetProcAddress(ntdll, "RtlGetVersion"))) : nullptr;
  OSVERSIONINFOW v{};
  v.dwOSVersionInfoSize = sizeof(v);
  if (fn && fn(&v) == 0)
    return std::to_string(v.dwMajorVersion) + "." + std::to_string(v.dwMinorVersion) + "." +
           std::to_string(v.dwBuildNumber);
  return "unknown";
#else
  struct utsname u;
  if (uname(&u) != 0) return "unknown";
  return std::string(std::begin(u.release), std::find(std::begin(u.release), std::end(u.release), '\0'));
#endif
}

std::string os_locale() {
#if defined(_WIN32)
  std::array<wchar_t, LOCALE_NAME_MAX_LENGTH> name;
  int n = GetUserDefaultLocaleName(name.data(), LOCALE_NAME_MAX_LENGTH);
  if (n <= 1) return "en-US";
  std::string out;
  for (int i = 0; i < n - 1; i++) out.push_back(static_cast<char>(name[i] < 128 ? name[i] : '?'));
  return out;
#else
  // POSIX: LC_ALL, LC_MESSAGES, LANG; "de_DE.UTF-8" becomes "de-DE".
  std::string v = env_utf8("LC_ALL");
  if (v.empty()) v = env_utf8("LC_MESSAGES");
  if (v.empty()) v = env_utf8("LANG");
  v = v.substr(0, v.find_first_of(".@"));
  if (v.empty() || v == "C" || v == "POSIX") return "en-US";
  for (char &c : v)
    if (c == '_') c = '-';
  return v;
#endif
}

const char *arch() {
#if defined(__x86_64__) || defined(_M_X64)
  return "x64";
#elif defined(__aarch64__) || defined(_M_ARM64)
  return "arm64";
#else
  return "unknown";
#endif
}

// Target window of a window.* call: the "label" argument or the caller.
std::optional<uint64_t> target(Runtime &rt, Request &r) {
  const json::Value *l = r.args.get("label");
  if (!l) return r.window_id;
  return rt.window_by_label(l->text());
}

void not_found(Request &r) {
  const json::Value *l = r.args.get("label");
  r.responder.respond(Result::error(code::kNotFound, "no window with label \"" + (l ? l->text() : std::string()) + "\""));
}

}  // namespace

void register_core_modules(Runtime &rt, const AppInfo &app, const AppDirs &dirs) {
  // ---- app ----
  rt.register_op("app.getInfo", {}, [app](Request &r) {
    json::Value o = json::Value::object();
    o.set("id", json::Value::string(app.id));
    o.set("name", json::Value::string(app.name));
    o.set("version", json::Value::string(app.version));
    o.set("runtimeVersion", json::Value::string(runtime_version()));
    r.responder.respond(Result::ok(std::move(o)));
  });
  rt.register_op("app.exit", {}, [&rt](Request &r) {
    const json::Value *c = r.args.get("code");
    int code = c ? static_cast<int>(c->as_int().value_or(0)) : 0;
    r.responder.respond(Result::ok());
    rt.quit(code);
  });

  // ---- window ----
  // Window state (P5a) lives in $APPDATA/window-state.json. It is loaded
  // before any window opens; the file is page-writable, so entries are
  // validated and clamped when applied.
  rt.configure_window_state(dirs.app_data, [](const char *level, const std::string &message) {
    std::fprintf(stderr, "tureen: window state: %s: %s\n", level, message.c_str());
  });
  rt.register_op("window.list", {}, [&rt](Request &r) {
    json::Value a = json::Value::array();
    for (const auto &w : rt.windows()) a.push(window_json(w));
    r.responder.respond(Result::ok(std::move(a)));
  });
  rt.register_op("window.getInfo", {}, [&rt](Request &r) {
    auto id = target(rt, r);
    auto info = id ? rt.window_info(*id) : std::nullopt;
    if (!info) return not_found(r);
    r.responder.respond(Result::ok(window_json(*info)));
  });
  rt.register_op("window.create", {}, [&rt](Request &r) {
    WindowOptions o;
    o.label = r.args.get("label")->text();
    if (rt.window_by_label(o.label)) {
      r.responder.respond(Result::error(code::kInvalidArgument, "a window with label \"" + o.label + "\" exists"));
      return;
    }
    // The "app-url" format guarantees a path ("/..." but not "//..."), so
    // the page stays on the app origin: tureen://app, or the loopback dev
    // server of a dev runtime, which is what the manifest windows load.
    if (const auto *v = r.args.get("url")) o.url = rt.page_origin() + v->text();
    else o.url = rt.page_origin() + "/index.html";
    if (const auto *v = r.args.get("title")) o.title = v->text();
    if (const auto *v = r.args.get("width")) o.width = static_cast<int>(v->as_int().value_or(o.width));
    if (const auto *v = r.args.get("height")) o.height = static_cast<int>(v->as_int().value_or(o.height));
    if (const auto *v = r.args.get("visible")) o.visible = v->as_bool();
    if (const auto *v = r.args.get("minWidth")) o.min_width = static_cast<int>(v->as_int().value_or(o.min_width));
    if (const auto *v = r.args.get("minHeight")) o.min_height = static_cast<int>(v->as_int().value_or(o.min_height));
    if (const auto *v = r.args.get("center")) o.center = v->as_bool();
    if (const auto *v = r.args.get("backgroundColor")) o.background_color = v->text();
    if (const auto *v = r.args.get("titleBarStyle")) {
      const std::string &t = v->text();
      o.title_bar_style =
          t == "hidden" ? TitleBarStyle::Hidden : t == "overlay" ? TitleBarStyle::Overlay : TitleBarStyle::Visible;
    }
    if (const auto *v = r.args.get("hiddenTitle")) o.hidden_title = v->as_bool();
    if (const auto *v = r.args.get("theme")) {
      const std::string &t = v->text();
      o.theme = t == "light" ? WindowTheme::Light : t == "dark" ? WindowTheme::Dark : WindowTheme::System;
    }
    if (const auto *v = r.args.get("state")) o.state = v->as_bool();
    if (const auto *v = r.args.get("preventOverflow")) o.prevent_overflow = v->as_bool();
    if (const auto *v = r.args.get("trafficLightPosition")) {
      o.has_traffic_light_position = true;
      o.traffic_light_x = static_cast<int>(v->get("x")->as_int().value_or(0));
      o.traffic_light_y = static_cast<int>(v->get("y")->as_int().value_or(0));
    }
    tureen_status created = TUREEN_OK;
    if (!rt.open_window(o, &created)) {
      if (created == TUREEN_UNSUPPORTED) {
        r.responder.respond(Result::error(
            code::kUnsupported,
            "the platform does not support the requested window chrome (titleBarStyle, hiddenTitle or theme)"));
        return;
      }
      r.responder.respond(Result::error(code::kInternal, "the window could not be created"));
      return;
    }
    r.responder.respond(Result::ok());
  });
  rt.register_op("window.close", {}, [&rt](Request &r) {
    auto id = target(rt, r);
    if (!id || !rt.window_info(*id)) return not_found(r);
    const json::Value *f = r.args.get("force");
    bool force = f && f->as_bool();
    r.responder.respond(Result::ok());  // reply first: closing the caller cancels its calls
    rt.request_close(*id, force);
  });
  rt.register_op("window.setCloseGuard", {}, [&rt](Request &r) {
    auto id = target(rt, r);
    if (!id || !rt.window_info(*id)) return not_found(r);
    rt.set_close_guard(*id, r.args.get("enabled")->as_bool());
    r.responder.respond(Result::ok());
  });
  rt.register_op("window.cancelClose", {}, [&rt](Request &r) {
    auto id = target(rt, r);
    if (!id || !rt.window_info(*id)) return not_found(r);
    rt.cancel_close(*id);
    r.responder.respond(Result::ok());
  });
  rt.register_op("window.startDragging", {}, [&rt](Request &r) {
    auto id = target(rt, r);
    if (!id || !rt.window_info(*id)) return not_found(r);
    tureen_status status = rt.start_window_drag(*id);
    if (status == TUREEN_UNSUPPORTED) {
      r.responder.respond(Result::error(code::kUnsupported,
                                        "the platform cannot start a window drag without a current mouse-down event"));
      return;
    }
    if (status != TUREEN_OK) {
      r.responder.respond(Result::error(code::kInternal, "the window drag could not start"));
      return;
    }
    r.responder.respond(Result::ok());
  });
  rt.register_op("window.setTitle", {}, [&rt](Request &r) {
    auto id = target(rt, r);
    if (!id || !rt.set_window_title(*id, r.args.get("title")->text())) return not_found(r);
    r.responder.respond(Result::ok());
  });
  rt.register_op("window.setSize", {}, [&rt](Request &r) {
    auto id = target(rt, r);
    int w = static_cast<int>(r.args.get("width")->as_int().value_or(0));
    int h = static_cast<int>(r.args.get("height")->as_int().value_or(0));
    if (!id || !rt.set_window_size(*id, w, h)) return not_found(r);
    r.responder.respond(Result::ok());
  });
  rt.register_op("window.setTheme", {}, [&rt](Request &r) {
    auto id = target(rt, r);
    if (!id || !rt.window_info(*id)) return not_found(r);
    const std::string &t = r.args.get("theme")->text();
    WindowTheme theme = t == "light" ? WindowTheme::Light : t == "dark" ? WindowTheme::Dark : WindowTheme::System;
    tureen_status status = rt.set_window_theme(*id, theme);
    if (status == TUREEN_UNSUPPORTED) {
      r.responder.respond(Result::error(code::kUnsupported,
                                        "the platform does not support the requested window appearance"));
      return;
    }
    if (status != TUREEN_OK) {
      r.responder.respond(Result::error(code::kInternal, "the window appearance could not be changed"));
      return;
    }
    r.responder.respond(Result::ok());
  });
  rt.register_op("window.setMaximized", {}, [&rt](Request &r) {
    auto id = target(rt, r);
    bool maximized = r.args.get("maximized")->as_bool();
    if (!id || !rt.set_window_maximized(*id, maximized)) return not_found(r);
    r.responder.respond(Result::ok());
  });
  rt.register_op("window.toggleMaximize", {}, [&rt](Request &r) {
    auto id = target(rt, r);
    if (!id || !rt.toggle_window_maximized(*id)) return not_found(r);
    r.responder.respond(Result::ok());
  });
  rt.register_op("window.focus", {}, [&rt](Request &r) {
    auto id = target(rt, r);
    if (!id || !rt.focus_window(*id)) return not_found(r);
    r.responder.respond(Result::ok());
  });
  for (bool visible : {true, false}) {
    rt.register_op(visible ? "window.show" : "window.hide", {}, [&rt, visible](Request &r) {
      auto id = target(rt, r);
      if (!id || !rt.window_info(*id)) return not_found(r);
      if (!rt.set_window_visible(*id, visible)) {
        r.responder.respond(Result::error(code::kInternal, "the window could not be shown or hidden"));
        return;
      }
      r.responder.respond(Result::ok());
    });
  }

  // ---- event ----
  rt.register_op("event.emit", {}, [&rt](Request &r) {
    const std::string &name = r.args.get("name")->text();
    for (const char *native : {"deeplink.open", "dragdrop.enter", "dragdrop.over", "dragdrop.leave", "dragdrop.drop",
                               "fs.change", "process.output", "process.exit", "menu.click", "notification.click",
                               "tray.click", "tray.menu", "updater.progress", "window.close-requested"}) {
      if (name == native) return r.responder.respond(Result::error(code::kPermissionDenied, "native event"));
    }
    const json::Value *p = r.args.get("payload");
    json::Value payload = p ? *p : json::Value();
    uint64_t to = 0;
    if (const json::Value *t = r.args.get("target")) {
      auto id = rt.window_by_label(t->text());
      if (!id) {
        r.responder.respond(Result::error(code::kNotFound, "no window with label \"" + t->text() + "\""));
        return;
      }
      to = *id;
    }
    rt.emit(to, name, payload);
    r.responder.respond(Result::ok());
  });

  // ---- path ----
  auto dir_op = [&rt](const char *name, std::string value) {
    rt.register_op(name, {}, [value, name](Request &r) {
      if (value.empty()) {
        r.responder.respond(Result::error(code::kNotFound, std::string(name) + ": the platform reports no directory"));
        return;
      }
      r.responder.respond(Result::ok(json::Value::string(value)));
    });
  };
  dir_op("path.appDataDir", dirs.app_data);
  dir_op("path.appConfigDir", dirs.app_config);
  dir_op("path.appCacheDir", dirs.app_cache);
  dir_op("path.appLogDir", dirs.app_log);
  dir_op("path.homeDir", dirs.home);
  dir_op("path.tempDir", dirs.temp);
  dir_op("path.resourceDir", dirs.resource);
  dir_op("path.executableDir", dirs.executable);
  dir_op("path.documentDir", dirs.document);
  dir_op("path.downloadDir", dirs.download);

  // ---- os ----
  rt.register_op("os.info", {}, [](Request &r) {
    json::Value o = json::Value::object();
    o.set("platform", json::Value::string(ops::platform_name(ops::current_platform())));
    o.set("arch", json::Value::string(arch()));
    o.set("version", json::Value::string(os_version()));
    o.set("locale", json::Value::string(os_locale()));
    r.responder.respond(Result::ok(std::move(o)));
  });
  rt.register_op("os.supports", {}, [](Request &r) {
    const ops::OpSpec *s = ops::find(r.args.get("op")->text());
    bool yes = s && (s->platforms & ops::current_platform()) != 0;
    r.responder.respond(Result::ok(json::Value::boolean(yes)));
  });
  rt.register_op("os.accentColor", {}, [](Request &r) {
    std::array<char, 8> hex{};
    tureen_status s = tureen_pal_accent_color(hex.data(), hex.size());
    hex.back() = '\0';
    json::Value o = json::Value::object();
    o.set("accent", s == TUREEN_OK ? json::Value::string(hex.data()) : json::Value());
    r.responder.respond(Result::ok(std::move(o)));
  });
}

}  // namespace tureen
