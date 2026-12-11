#include "migrate.h"

#include <stdexcept>

// Source rewriting, the Tauri inventory scanners, typed command stubs, the
// component script extractor and the Vite config patcher on arbitrary text.
// The input is read as JS, Rust and Cargo.toml in turn.
extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  if (size > 4096) return 0;
  namespace m = tureen::cli::migration;
  std::string src(reinterpret_cast<const char *>(data),size);
  for (bool tauri : {false,true}) {
    m::Plan p;
    m::source(p,"source.js",src,tauri,true);
  }
  m::Plan typed;
  typed.ops = {{"save_note","app.saveNote"},{"load","app.load"}};
  m::source(typed,"source.ts",src,true,false);
  std::vector<m::JsImport> imports;
  std::vector<m::JsCall> calls;
  m::scan_js(src,imports,calls);
  for (const auto &im : imports)
    for (const auto &name : im.names) m::map_frontend(im.module,name);
  m::RustScan rust;
  try {
    m::scan_rust("src/lib.rs",src,rust);
  } catch (const std::runtime_error &) {
    // Token limit; inputs here are far below it.
  }
  m::resolve_types(rust);
  for (auto &c : rust.commands) c.op = m::op_name("app",c.name);
  m::stubs("app",rust.commands);
  m::commands_ts(rust.commands,false);
  m::commands_ts(rust.commands,true);
  std::vector<m::JsImport> blockImports;
  std::vector<m::JsCall> blockCalls;
  m::scan_js(m::script_blocks(src),blockImports,blockCalls);
  std::string patched, why;
  m::patch_vite(src,"./tureen-shim/vite.mjs",patched,why);
  std::vector<m::CargoRef> plugins;
  m::module_from_package(m::scan_cargo(src,plugins));
  for (const auto &pl : plugins) m::map_plugin(pl.name);
  auto parsed = tureen::json::parse(src);
  if (parsed.ok()) {
    m::V permissions = m::V::array(), scopes = m::V::object();
    m::map_permission(parsed.value,permissions,scopes);
    for (const auto &x : parsed.value.items()) m::map_permission(x,permissions,scopes);
  }
  return 0;
}
