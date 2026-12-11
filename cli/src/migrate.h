#pragma once
#include <map>
#include <string>
#include <vector>
#include "json.h"

namespace tureen::cli {
int migrate_main(const std::vector<std::string> &args);

namespace migration {
using V = json::Value;
struct Plan {
  V windows = V::array(), caps = V::array(), findings = V::array();
  size_t finding_bytes = 0;
  // Tauri command name -> Tureen operation, set by --stubs. Literal invoke
  // calls of these commands are renamed when the file is unambiguous.
  std::map<std::string, std::string> ops;
  void note(const std::string &file, size_t line, std::string item, std::string action, bool mapped = false);
};
std::string source(Plan &, const std::string &file, const std::string &input, bool tauri, bool main);

// Lexical references in frontend code (migrate_source.cpp).
struct JsImport {
  std::string module;
  std::vector<std::string> names;  // imported names; "*" for default or namespace, "(dynamic)"
  size_t line = 0;
};
struct JsCall {
  std::string callee, first, second;  // literal string arguments, or empty
  size_t line = 0;
};
void scan_js(const std::string &input, std::vector<JsImport> &imports, std::vector<JsCall> &calls);

// Rust and Cargo inventory of a Tauri project (migrate_tauri.cpp). Pure
// functions over file contents: no filesystem access.
struct RustParam {
  std::string name, js, type;
  V schema;
  bool optional = false;
  std::string injected;  // non-empty: supplied by Tauri, not by the page
};
struct RustCommand {
  std::string name, file, op, signature, ret, error;
  size_t line = 0;
  bool async = false, fallible = false, snake = false;
  std::vector<RustParam> params;
  V result;
};
struct RustRef {
  std::string kind, name, file, detail;  // kind: emit, listen, plugin, register, native
  size_t line = 0;
};
struct RustScan {
  std::vector<RustCommand> commands;
  std::vector<RustRef> refs;
};
void scan_rust(const std::string &file, const std::string &input, RustScan &out);
struct CargoRef {
  std::string name, section;
  size_t line = 0;
};
// [package] name and tauri-plugin-* dependencies.
std::string scan_cargo(const std::string &input, std::vector<CargoRef> &plugins);

// Mapping tables.
struct Mapping {
  std::string status, tureen, note;  // status: mapped, partial, manual, not-implemented, n.a.
};
Mapping map_plugin(const std::string &plugin);
Mapping map_frontend(const std::string &module, const std::string &name);
// Tauri permission (string or object) -> suggested Tureen permissions and
// scopes ({"fs":[...],"shell":[...],"http":[...]}).
Mapping map_permission(const V &perm, V &permissions, V &scopes);
std::string op_name(const std::string &module, const std::string &rust_fn);
bool builtin_module(const std::string &name);
std::string module_from_package(const std::string &package);

// Stub files for --stubs: path relative to the project -> contents.
std::map<std::string, std::string> stubs(const std::string &module, const std::vector<RustCommand> &commands);
}  // namespace migration
}  // namespace tureen::cli
