// tureen.json (specs/core/API_DESIGN.md#configuration): the parts the
// runtime and `tureen permissions` read. JSONC comments are accepted.
// Unknown keys in the sections parsed here are errors; sections owned by
// later phases (plugins) must be objects and are kept for the tools that
// own them.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "json.h"
#include "policy.h"

namespace tureen {

struct AppInfo {
  std::string id = "dev.tureen.app";
  std::string name = "Tureen app";
  std::string version = "0.0.0";
};

// Window chrome (P5a). The values match the strings in tureen.json and
// runtime/ops/window.json.
enum class TitleBarStyle : uint8_t { Visible = 0, Hidden = 1, Overlay = 2 };
enum class WindowTheme : uint8_t { System = 0, Light = 1, Dark = 2 };

struct WindowSpec {
  std::string label, title, url = "/index.html";
  int width = 800, height = 600;
  int min_width = 0, min_height = 0;  // 0: no minimum beyond the platform
  bool visible = true;  // false: opened hidden at start; window.show shows it
  // Tureen centers by default; Tauri does not. `center` applies only when a
  // state file has no usable geometry for the label.
  bool center = true;
  std::string background_color;  // "#RRGGBB" or "#RRGGBBAA"; empty: platform default
  TitleBarStyle title_bar_style = TitleBarStyle::Visible;
  bool hidden_title = false;
  WindowTheme theme = WindowTheme::System;
  bool state = false;           // persist and restore geometry across restarts
  bool prevent_overflow = true; // keep the window reachable when moved off-screen
  // macOS: inset the three traffic lights for a custom title bar. x and y are
  // logical pixels; y raises the title-bar container to at least
  // close.height + y (never below the native height). Other platforms ignore
  // the fields (Tauri does the same).
  bool has_traffic_light_position = false;
  int traffic_light_x = 0, traffic_light_y = 0;
};

// "frontend" (Phase 4): where `tureen dev` gets the pages.
struct FrontendSpec {
  std::string root = ".";          // static files, relative to the project
  std::string dev_server = "auto";  // "auto", "vite" or "none"
  std::string dev_url;              // a dev server the user runs (loopback)
  std::string dist;                 // built files for `tureen build`; empty: root
  std::string build_command;        // run by `tureen build` before packing
};

// macOS keys of the bundle metadata written into Info.plist.
struct BundleMacos {
  std::string minimum_system_version = "11.0";  // LSMinimumSystemVersion
  std::string category;                         // LSApplicationCategoryType
};

// "bundle": what `tureen build` stages into the app and the metadata it
// writes (specs/core/API_DESIGN.md#configuration). Every path is relative to
// the project root.
struct BundleSpec {
  std::vector<std::string> external_bin;  // executables, staged next to the app executable
  std::vector<std::string> resources;     // files or directories
  std::string icon;                       // .icns on macOS
  std::string copyright;                  // NSHumanReadableCopyright
  BundleMacos macos;
};

struct PluginSpec {
  std::string name;
  std::string path;   // project-relative package directory
  std::string start = "lazy";  // "lazy" or "eager"
};

struct Manifest {
  AppInfo app;
  FrontendSpec frontend;
  std::vector<WindowSpec> windows;
  std::vector<policy::Capability> capabilities;
  std::optional<std::string> csp;
  BundleSpec bundle;
  json::Value modules;  // "modules": checked by parse_module_config
  std::vector<PluginSpec> plugins;
  bool has_plugins = false;
};

// Removes // and /* */ comments outside strings. Returns nullopt for an
// unterminated block comment.
std::optional<std::string> strip_jsonc(std::string_view text);

std::optional<Manifest> parse_manifest(std::string_view text, std::string &error);

// A relative path inside the project: no leading "/", "\\" or drive, no
// "." or ".." segments other than a lone ".".
bool valid_project_path(std::string_view p);

// http on a loopback host (127.0.0.1, localhost, [::1]) with a port.
bool valid_dev_url(std::string_view url);

// Reverse-DNS app id: at least two dot-separated segments of
// [A-Za-z0-9-], each starting with a letter, at most 128 bytes.
bool valid_app_id(std::string_view id);

// Plugin package name: lowercase [a-z][a-z0-9-]{0,31}, not a core module.
bool valid_plugin_name(std::string_view name);

}  // namespace tureen
