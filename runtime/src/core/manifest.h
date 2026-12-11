// tureen.json (specs/core/API_DESIGN.md#configuration): the parts the
// runtime and `tureen permissions` read. JSONC comments are accepted.
// Unknown keys in the sections parsed here are errors; sections owned by
// later phases (bundle, plugins) must be objects and are kept for the tools
// that own them.
#pragma once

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

struct WindowSpec {
  std::string label, title, url = "/index.html";
  int width = 800, height = 600;
  bool visible = true;  // false: opened hidden at start; window.show shows it
};

// "frontend" (Phase 4): where `tureen dev` gets the pages.
struct FrontendSpec {
  std::string root = ".";          // static files, relative to the project
  std::string dev_server = "auto";  // "auto", "vite" or "none"
  std::string dev_url;              // a dev server the user runs (loopback)
  std::string dist;                 // built files for `tureen build`; empty: root
  std::string build_command;        // run by `tureen build` before packing
};

struct Manifest {
  AppInfo app;
  FrontendSpec frontend;
  std::vector<WindowSpec> windows;
  std::vector<policy::Capability> capabilities;
  std::optional<std::string> csp;
  json::Value modules;  // "modules": checked by parse_module_config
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

}  // namespace tureen
