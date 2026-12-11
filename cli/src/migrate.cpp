#include "migrate.h"
#include "common.h"
#include "manifest.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>

namespace tureen::cli {
namespace {
namespace fs = std::filesystem;
using migration::V;
using migration::Plan;
using S = std::string;
using Paths = std::set<fs::path>;
V str(S s) { return V::string(std::move(s)); }
V record(std::initializer_list<std::pair<S,V>> fields) {
  V out=V::object();
  for (const auto &kv:fields) out.set(kv.first,kv.second);
  return out;
}
const V &field(const V &o, const S &k) {
  static const V missing;
  auto x = o.get(k);
  return x ? *x : missing;
}
// A literal key would bind a temporary string and trip -Wdangling-reference.
const V &field(const V &o, const char *k) { return field(o, S(k)); }
S val(const V &o, const S &k, S alt = {}) {
  auto &x = field(o,k);
  return x.is_string() ? x.text() : alt;
}
bool oneof(const S &x, std::initializer_list<S> list) { return std::find(list.begin(),list.end(),x)!=list.end(); }
struct Project {
  fs::path root;
  Paths files;
  Plan p;
  size_t bytes = 0;
  S read(const fs::path &path) {
    auto f = root/path;
    if (!files.count(path) || !fs::is_regular_file(fs::symlink_status(f)) || fs::file_size(f) > (1u<<20))
      throw std::runtime_error(path.generic_string()+": missing, linked or larger than 1 MiB");
    auto data = read_file(f.string(),1u<<20);
    if (!data || !json::valid_utf8(*data) || data->find('\0')!=S::npos || (bytes += data->size()) > (32u<<20))
      throw std::runtime_error(path.generic_string()+": unreadable, non-text or project exceeds 32 MiB");
    return *data;
  }
  V object(const fs::path &f) {
    auto r = json::parse(read(f));
    if (!r.ok() || !r.value.is_object()) throw std::runtime_error(f.generic_string()+": expected JSON object");
    return std::move(r.value);
  }
  void inventory() {
    size_t entries = 0;
    for (auto it = fs::recursive_directory_iterator(root); it!=fs::recursive_directory_iterator(); ++it) {
      if (++entries>100000) throw std::runtime_error("project entry limit exceeded");
      auto rel = it->path().lexically_relative(root);
      auto name = rel.filename().string();
      if (oneof(name,{".git","node_modules","target","dist","build",".tureen"})) { it.disable_recursion_pending(); continue; }
      auto status = it->symlink_status();
      if (fs::is_symlink(status)) p.note(rel.generic_string(),0,"symbolic link","Not followed; inspect separately.");
      else if (fs::is_regular_file(status)) files.insert(rel);
    }
  }
};

void unmapped(Plan &p,const S &f,const V &o,const S &prefix,std::initializer_list<S> keys) {
  for (auto &kv:o.fields()) if (!oneof(kv.first,keys))
    p.note(f,0,prefix+kv.first,"Review manually; not copied.");
}

bool labels(const V &v) {
  if (!v.is_array() || v.items().empty()) return false;
  for (auto &s:v.items())
    if (!s.is_string() || !ops::check_format("window-label",s.text())) return false;
  return true;
}
// Only activate grants when all contributing ACL inputs can be interpreted.
// In particular an unrecognized deny in a second file must not disappear.
bool capability(Plan &p, const S &file, const V &src) {
  bool safe = true;
  V cap = V::object(), perms = V::array(), scopes = V::object();
  for (auto &kv:src.fields()) if (!oneof(kv.first,{"$schema","identifier","description","windows","permissions"})) {
    safe = false; p.note(file,0,kv.first,"Untranslated capability constraint.");
  }
  const V &w = field(src,"windows");
  if (!labels(w) || !ops::check_format("window-label",val(src,"identifier")) || !field(src,"permissions").is_array()) {
    safe = false; p.note(file,0,"capability selectors","Require an identifier, explicit window labels and permissions.");
  }
  cap.set("id",field(src,"identifier"));
  cap.set("windows",w);
  if (src.get("description")) cap.set("description",field(src,"description"));
  for (auto &perm:field(src,"permissions").items()) {
    S id = perm.is_string()?perm.text():val(perm,"identifier");
    S target;
    if (perm.is_string() && id=="process:allow-exit") target="app:exit";
    if (perm.is_string() && id=="core:window:allow-close" && w.items().size()==1) {
      target="window:close";
      if (!scopes.get("window")) scopes.set("window",record({{"allow",w}}));
    }
    if (id=="opener:allow-open-url" && perm.fields().size()==2 && !scopes.get("shell")) {
      V allow=V::array(); bool ok=true;
      for (auto &rule:field(perm,"allow").items()) {
        S url=val(rule,"url");
        if (rule.fields().size()!=1 || url.rfind("https://",0)!=0 ||
            url.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-.:/_")!=S::npos) ok=false;
        allow.push(str(url));
      }
      if (ok && !allow.items().empty()) { target="shell:open"; scopes.set("shell",record({{"allow",allow}})); }
    }
    if (target.empty()) { safe=false; p.note(file,0,json::write(perm),"Permission or scope requires review."); }
    else { perms.push(str(target)); p.note(file,0,id,"Candidate: "+target+" (only active if ACL migration is complete)."); }
  }
  if (safe) {
    cap.set("permissions",std::move(perms));
    cap.set("scopes",std::move(scopes));
    p.caps.push(std::move(cap));
  }
  return safe;
}

void tauri(Project &pr,V &app,V &manifest) {
  fs::path base = pr.files.count("src-tauri/tauri.conf.json")?"src-tauri":"";
  fs::path path=base/"tauri.conf.json";
  S file=path.generic_string();
  auto cfg=pr.object(path);
  app=record({{"id",field(cfg,"identifier")},{"name",str(val(cfg,"productName","Migrated app"))},
              {"version",str(val(cfg,"version","0.0.0"))}});
  pr.p.note(file,0,"identifier","Copied to app.id.",true);
  unmapped(pr.p,file,cfg,"",{"$schema","identifier","productName","version","app","build","plugins"});
  unmapped(pr.p,file,field(cfg,"plugins"),"plugins.",{});
  auto &a=field(cfg,"app"), &sec=field(a,"security"), &build=field(cfg,"build");
  unmapped(pr.p,file,a,"app.",{"windows","security"});
  unmapped(pr.p,file,sec,"app.security.",{"csp"});
  if (sec.get("csp")) {
    if (field(sec,"csp").is_string()) manifest.set("security",record({{"csp",field(sec,"csp")}}));
    else pr.p.note(file,0,"app.security.csp","Review object or disabled CSP; not copied.");
  }
  V frontend=V::object();
  unmapped(pr.p,file,build,"build.",{"devUrl","frontendDist"});
  if (build.get("devUrl")) {
    if (valid_dev_url(val(build,"devUrl"))) frontend.set("devUrl",field(build,"devUrl"));
    else pr.p.note(file,0,"build.devUrl","Only loopback development URLs are supported.");
  }
  S dist=(base/val(build,"frontendDist")).lexically_normal().generic_string();
  if (val(build,"frontendDist").empty() || !valid_project_path(dist) || dist=="." ||
      val(build,"frontendDist").find(':')!=S::npos) {
    dist="dist";
    pr.p.note(file,0,"frontendDist","Provisional dist directory; select built assets, not the project root.");
  }
  frontend.set("dist",str(dist));
  frontend.set("root",str(dist));
  manifest.set("frontend",frontend);
  bool safe=!sec.get("capabilities");
  if (a.get("windows") && !field(a,"windows").is_array()) throw std::runtime_error("app.windows: expected array");
  for (auto &w:field(a,"windows").items()) {
    if (!w.is_object()) throw std::runtime_error("app.windows: expected window objects");
    V win=V::object();
    S label=val(w,"label","main");
    if (!ops::check_format("window-label",label)) {
      pr.p.note(file,0,"window.label: "+label,"Invalid Tureen window label; using main.");
      label="main";
    }
    win.set("label",str(label));
    for (auto &kv:w.fields()) {
      // Copy only values the manifest accepts; anything else becomes a finding.
      if (kv.first=="title") {
        if (kv.second.is_string() && !kv.second.text().empty() && kv.second.text().size()<=1024) win.set("title",kv.second);
        else pr.p.note(file,0,"window.title","Empty or invalid title; not copied.");
      } else if (oneof(kv.first,{"width","height"})) {
        auto x=kv.second.is_number()?kv.second.as_int():std::nullopt;
        if (x && *x>=100 && *x<=16384) win.set(kv.first,kv.second);
        else pr.p.note(file,0,"window."+kv.first,"Size outside 100-16384 or not an integer; not copied.");
      } else if (kv.first=="url") {
        S url=kv.second.text();
        if (valid_project_path(url) && url.find(':')==S::npos) url="/"+url;
        if (ops::check_format("app-url",url)) win.set("url",str(url));
        else { safe=false; pr.p.note(file,0,"window.url: "+url,"Remote or invalid page; no grants migrated."); }
      } else if (kv.first!="label") pr.p.note(file,0,"window."+kv.first,"Review unsupported window option.");
    }
    pr.p.windows.push(std::move(win));
  }
  for (auto &f:pr.files) {
    if (f.parent_path()==base/"capabilities" && f.extension()==".json")
      safe=capability(pr.p,f.generic_string(),pr.object(f)) && safe;
    else if (f.parent_path()==base/"capabilities" || (f.parent_path()==base && f!=path && f.filename().string().rfind("tauri.",0)==0)) {
      safe=false; pr.p.note(f.generic_string(),0,"additional configuration","Review before enabling capabilities.");
    }
  }
  for (auto &row:pr.p.findings.items()) if (val(row,"item")=="symbolic link") safe=false;
  if (!safe) {
    pr.p.caps=V::array();
    pr.p.note(file,0,"capabilities","All grants withheld: unresolved ACL, external URL or configuration selection.");
  }
}

// ---- Tauri backend inventory (--report, --stubs) --------------------------------------------

struct Backend {
  fs::path base;
  S package, module;
  migration::RustScan rust;
  std::vector<migration::CargoRef> cargo;
};

bool under(const fs::path &f, const fs::path &dir) {
  S d = dir.generic_string();
  return d.empty() || d == "." || f.generic_string().rfind(d + "/", 0) == 0;
}

Backend backend(Project &pr, const S &module) {
  Backend b;
  b.base = pr.files.count("src-tauri/tauri.conf.json") || pr.files.count("src-tauri/Cargo.toml") ? "src-tauri" : "";
  fs::path cargo = b.base/"Cargo.toml";
  if (pr.files.count(cargo)) b.package = migration::scan_cargo(pr.read(cargo), b.cargo);
  else pr.p.note(cargo.generic_string(), 0, "Cargo.toml", "Not found: plugin dependencies are unknown.");
  for (auto &f : pr.files) {
    if (f.extension() != ".rs") continue;
    if (!under(f, b.base/"src")) {
      pr.p.note(f.generic_string(), 0, "Rust source outside " + (b.base/"src").generic_string(),
                "Not scanned: review build scripts and workspace crates manually.");
      continue;
    }
    migration::scan_rust(f.generic_string(), pr.read(f), b.rust);
  }
  b.module = module.empty() ? migration::module_from_package(b.package) : module;
  for (auto &c : b.rust.commands) c.op = migration::op_name(b.module, c.name);
  return b;
}

V entry(std::initializer_list<std::pair<S, V>> fields, const migration::Mapping &m) {
  V out = record(fields);
  out.set("status", str(m.status));
  if (!m.tureen.empty()) out.set("tureen", str(m.tureen));
  out.set("note", str(m.note));
  return out;
}
V num(size_t n) { return V::number(static_cast<int64_t>(n)); }

migration::Mapping native_ref(const S &name) {
  if (name == "manage") return {"manual", "", "Keep state in an object owned by the host and captured by handlers, or in TS module state."};
  if (name == "setup") return {"manual", "", "Startup code: run it in a custom host before rt.run(), or from the page on load."};
  if (name == "on_window_event" || name == "on_page_load")
    return {"manual", "", "Use rt.on_window_closed or rt.on_last_window_closed in a custom host; other window events are not implemented."};
  if (name == "on_menu_event") return {"partial", "menu", "Menu clicks arrive as the menu.click event in the page."};
  if (name == "on_tray_icon_event") return {"partial", "tray", "Tray activations arrive as tray.click and tray.menu events."};
  if (name.find("uri_scheme_protocol") != S::npos)
    return {"not-implemented", "", "Custom URI schemes are not implemented; assets are served from tureen://app."};
  if (name == "invoke_system") return {"not-implemented", "", "The IPC transport is fixed."};
  if (name == "Command::new") return {"partial", "process", "Declare the program in modules.process.commands and call process.run or process.spawn."};
  if (name == "Command::new_sidecar") return {"not-implemented", "", "Sidecars are not implemented; use a declared process command."};
  if (name.rfind("fs::", 0) == 0) return {"partial", "fs", "fs module calls, limited by fs scopes; or std::filesystem in a native operation."};
  if (name == "reqwest") return {"partial", "http", "http.fetch with an http URL scope."};
  if (name == "rusqlite" || name == "sqlx") return {"not-implemented", "", "The sql module is not implemented; use store, a process command or a native operation."};
  if (name == "keyring") return {"not-implemented", "", "No secrets module; use a native operation or a process command."};
  if (name.rfind("async_runtime::", 0) == 0) return {"manual", "", "Background work: rt.submit in a custom host, or a blocking operation."};
  if (name.rfind("plugin::Builder", 0) == 0) return {"manual", "", "App plugin: port its commands like app commands."};
  return {"manual", "", "Review manually."};
}

migration::Mapping event_mapping(const S &side, const S &kind, const S &name) {
  if (name == "(dynamic)") return {"manual", "", "Event name is not a literal: check it against the event-name format."};
  bool ok = ops::check_format("event-name", name);
  migration::Mapping m;
  if (side == "rust") {
    m = kind == "emit" ? migration::Mapping{"manual", "rt.emit", "Native emit: rt.emit in a custom host, or emit from TS with event.emit."}
                       : migration::Mapping{"manual", "rt.on_event", "Native listener: rt.on_event in a custom host; the page sends with emitToNative."};
  } else if (kind == "listen" || kind == "once") {
    m = {"mapped", "listen", "listen from @tureen/api; no permission needed."};
  } else {
    m = {"partial", "event.emit", "Needs event:emit with this name in capabilities[].scopes.event."};
  }
  if (!ok) {
    if (m.status == "mapped") m.status = "partial";
    m.note += " Rename it: event names allow only letters, digits and _ . : -.";
  }
  return m;
}

int port_report(Project &pr, const S &module, bool machine) {
  pr.inventory();
  Backend b = backend(pr, module);
  V commands = V::array(), events = V::array(), plugins = V::array(), caps = V::array(), frontend = V::array(),
    invokes = V::array(), native = V::array(), gaps = V::array(), permissions = V::array(), scopes = V::object();
  // Plugins from Cargo, Rust, configuration and frontend imports.
  std::map<S, std::set<S>> seen;
  for (auto &c : b.cargo) seen[c.name].insert("Cargo.toml");
  std::set<S> registered;
  for (auto &r : b.rust.refs) {
    if (r.kind == "plugin") seen[r.name].insert("rust");
    if (r.kind == "register") registered.insert(r.name);
  }
  fs::path conf = b.base/"tauri.conf.json";
  if (pr.files.count(conf)) {
    V cfg = pr.object(conf);
    for (auto &kv : field(cfg, "plugins").fields()) seen[kv.first].insert("tauri.conf.json");
    if (field(field(cfg, "app"), "security").get("capabilities"))
      caps.push(entry({{"file", str(conf.generic_string())}, {"permission", str("app.security.capabilities")}},
                      {"manual", "", "Inline capabilities: translate them like capability files."}));
  }
  std::vector<migration::JsImport> imports;
  std::vector<migration::JsCall> calls;
  std::map<S, std::pair<size_t, size_t>> spans;  // file -> range in imports/calls
  for (auto &f : pr.files) {
    if (!oneof(f.extension().string(), {".js", ".jsx", ".ts", ".tsx", ".mts", ".cts", ".mjs", ".cjs"})) continue;
    size_t i0 = imports.size(), c0 = calls.size();
    migration::scan_js(pr.read(f), imports, calls);
    for (size_t i = i0; i < imports.size(); i++) {
      auto &im = imports[i];
      if (im.module.rfind("@tauri-apps/plugin-", 0) == 0) seen[im.module.substr(19)].insert("frontend");
      for (auto &name : im.names)
        frontend.push(entry({{"file", str(f.generic_string())}, {"line", num(im.line)}, {"module", str(im.module)},
                             {"name", str(name)}},
                            migration::map_frontend(im.module, name == "default" || name == "(dynamic)" ? "*" : name)));
    }
    for (size_t i = c0; i < calls.size(); i++) {
      auto &c = calls[i];
      if (c.callee == "invoke") {
        migration::Mapping m{"manual", "", "No #[tauri::command] with this name was found."};
        if (c.first.empty()) m.note = "Command name is not a literal.";
        else if (c.first.rfind("plugin:", 0) == 0) m.note = "Direct call of a plugin command: use the matching SDK module.";
        for (auto &cmd : b.rust.commands)
          if (cmd.name == c.first && !cmd.op.empty()) m = {"mapped", cmd.op, "Call operation " + cmd.op + " (migrate --stubs renames it)."};
        invokes.push(entry({{"file", str(f.generic_string())}, {"line", num(c.line)},
                            {"command", str(c.first.empty() ? "(dynamic)" : c.first)}}, m));
      } else {
        S kind = c.callee == "emitTo" ? "emit" : c.callee;
        S name = c.callee == "emitTo" ? c.second : c.first;
        if (name.empty()) name = "(dynamic)";
        events.push(entry({{"side", str("frontend")}, {"kind", str(c.callee)}, {"name", str(name)},
                           {"file", str(f.generic_string())}, {"line", num(c.line)}},
                          event_mapping("frontend", kind, name)));
      }
    }
  }
  for (auto &kv : seen) {
    V from = V::array();
    for (auto &x : kv.second) from.push(str(x));
    plugins.push(entry({{"name", str(kv.first)}, {"sources", from}}, migration::map_plugin(kv.first)));
  }
  // Commands.
  std::set<S> found;
  for (auto &c : b.rust.commands) {
    found.insert(c.name);
    V params = V::array();
    S note = "Port the body: TS over SDK modules, a declared process command or a native operation (--stubs).";
    for (auto &p : c.params) {
      V x = record({{"name", str(p.name)}, {"js", str(p.js)}, {"type", str(p.type)}});
      if (!p.injected.empty()) x.set("injected", str(p.injected));
      if (p.injected == "Channel") note += " Channel parameter: no channels; use events or a stream.";
      params.push(std::move(x));
    }
    if (!registered.count(c.name)) note += " Not listed in generate_handler!.";
    if (c.op.empty()) note += " No valid operation name: rename it.";
    commands.push(entry({{"name", str(c.name)}, {"file", str(c.file)}, {"line", num(c.line)}, {"op", str(c.op)},
                         {"async", V::boolean(c.async)}, {"signature", str(c.signature)}, {"params", params},
                         {"result", c.result}}, {"manual", c.op, note}));
  }
  for (auto &r : b.rust.refs) {
    if (r.kind == "register" && !found.count(r.name))
      commands.push(entry({{"name", str(r.name)}, {"file", str(r.file)}, {"line", num(r.line)}},
                          {"manual", "", "Registered in generate_handler! but its #[tauri::command] was not found (macro, path or other crate)."}));
    else if (r.kind == "emit" || r.kind == "listen")
      events.push(entry({{"side", str("rust")}, {"kind", str(r.detail)}, {"name", str(r.name)}, {"file", str(r.file)},
                         {"line", num(r.line)}}, event_mapping("rust", r.kind, r.name)));
    else if (r.kind == "native")
      native.push(entry({{"name", str(r.name)}, {"file", str(r.file)}, {"line", num(r.line)}}, native_ref(r.name)));
  }
  // Capabilities.
  for (auto &f : pr.files) {
    if (f.parent_path() != b.base/"capabilities") continue;
    if (f.extension() != ".json") {
      caps.push(entry({{"file", str(f.generic_string())}, {"permission", str("(file)")}},
                      {"manual", "", "Only JSON capability files are read; translate this file manually."}));
      continue;
    }
    V cap = pr.object(f);
    for (auto &perm : field(cap, "permissions").items()) {
      S id = perm.is_string() ? perm.text() : val(perm, "identifier");
      caps.push(entry({{"file", str(f.generic_string())}, {"permission", str(id)}},
                      migration::map_permission(perm, permissions, scopes)));
    }
  }
  // Summary and gaps.
  std::map<S, size_t> counts;
  for (auto *section : {&commands, &invokes, &events, &plugins, &caps, &frontend, &native}) {
    for (auto &x : section->items()) {
      S st = val(x, "status");
      counts[st]++;
      if (st == "not-implemented") {
        S item = val(x, "name", val(x, "permission", val(x, "command")));
        if (x.get("module")) item = val(x, "module") + " " + item;
        gaps.push(record({{"item", str(item)}, {"file", str(val(x, "file"))}, {"line", x.get("line") ? *x.get("line") : num(0)},
                          {"note", str(val(x, "note"))}}));
      }
    }
  }
  V summary = V::object();
  for (const char *st : {"mapped", "partial", "manual", "not-implemented", "n.a."}) summary.set(st, num(counts[st]));
  V out = V::object();
  out.set("from", str("tauri"));
  out.set("package", str(b.package));
  out.set("module", str(b.module));
  out.set("summary", summary);
  out.set("commands", commands);
  out.set("invokes", invokes);
  out.set("events", events);
  out.set("plugins", plugins);
  out.set("capabilities", caps);
  out.set("suggested", record({{"permissions", permissions}, {"scopes", scopes}}));
  out.set("frontend", frontend);
  out.set("native", native);
  out.set("gaps", gaps);
  out.set("findings", pr.p.findings);
  if (machine) { print_ok(out); return kOk; }
  S text = "# Tauri port report\n\nModule for app operations: " + b.module + "\n\n";
  for (const char *st : {"mapped", "partial", "manual", "not-implemented", "n.a."})
    text += "    " + S(st) + ": " + std::to_string(counts[st]) + "\n";
  for (auto &[title, list] : std::initializer_list<std::pair<const char *, const V *>>{
           {"Commands", &commands}, {"Invoke calls", &invokes}, {"Events", &events}, {"Plugins", &plugins},
           {"Capabilities", &caps}, {"Frontend imports", &frontend}, {"Native Rust", &native}}) {
    if (list->items().empty()) continue;
    text += S("\n## ") + title + "\n\n";
    for (auto &x : list->items()) {
      S item = val(x, "name", val(x, "permission", val(x, "command")));
      if (x.get("module")) item = val(x, "module") + " " + item;
      S line = val(x, "status") + " " + item;
      if (x.get("file")) line += " (" + val(x, "file") + (x.get("line") ? ":" + field(x, "line").text() : S()) + ")";
      if (x.get("tureen")) line += " -> " + val(x, "tureen");
      line += " — " + val(x, "note");
      for (char &c : line) if (static_cast<unsigned char>(c) < 32) c = ' ';
      text += "    " + line + "\n";
    }
  }
  if (!pr.p.findings.items().empty()) text += "\n## Notes\n\n";
  for (auto &r : pr.p.findings.items()) {
    S line = val(r, "file") + ":" + field(r, "line").text() + " " + val(r, "item") + " — " + val(r, "action");
    for (char &c : line) if (static_cast<unsigned char>(c) < 32) c = ' ';
    text += "    " + line + "\n";
  }
  std::fputs(text.c_str(), stdout);
  return kOk;
}

S markdown(const V &rows) {
  S md="# Migration report\n\nLines with 0 refer to the configuration or file as a whole.\n\n";
  for (auto &r:rows.items()) {
    // Indented code blocks keep arbitrary project text inert in Markdown.
    S text=val(r,"status")+" "+val(r,"file")+":"+field(r,"line").text()+" "+val(r,"item")+" — "+val(r,"action");
    for (char &c:text) if (static_cast<unsigned char>(c)<32) c=' ';
    md+="    "+text+"\n";
  }
  return md;
}

S diff(const S &name,const S &before,const S &after) {
  auto lines=[](const S &s,char sign) {
    std::istringstream in(s); S out,line;
    while (std::getline(in,line)) out+=sign+line+"\n";
    if (!s.empty() && s.back()!='\n') out+="\\ No newline at end of file\n";
    return out;
  };
  auto count=[](const S &s){return std::to_string(std::count(s.begin(),s.end(),'\n')+(!s.empty()&&s.back()!='\n'));};
  return "--- "+(before.empty()?"/dev/null":"a/"+name)+"\n+++ b/"+name+"\n@@ -"+(before.empty()?"0":"1")+","+count(before)+
      " +1,"+count(after)+" @@\n"+lines(before,'-')+lines(after,'+');
}

int migrate(Project &pr,const S &from,bool write,bool machine,bool stub,const S &module) {
  pr.inventory();
  V manifest=V::object(), app=V::object();
  S main;
  if (from=="tauri") tauri(pr,app,manifest);
  else {
    auto pkg=pr.object("package.json");
    manifest.set("frontend",record({{"root",str("dist")},{"dist",str("dist")}}));
    main=fs::path(val(pkg,"main","index.js")).lexically_normal().generic_string();
    S id=val(field(pkg,"build"),"appId");
    if (!valid_app_id(id)) { id="dev.tureen.migrated"; pr.p.note("package.json",0,"app.id","Replace the provisional reverse-DNS identifier."); }
    app=record({{"id",str(id)},{"name",str(val(pkg,"productName",val(pkg,"name","Migrated app")))},
                {"version",str(val(pkg,"version","0.0.0"))}});
    pr.p.note(main,0,"Node main process","No direct equivalent. Port to SDK operations, a native plugin or a sidecar.");
    if (!pr.files.count(main)) pr.p.note("package.json",0,"main: "+main,"Entry not found in inspected source.");
    unmapped(pr.p,"package.json",pkg,"",{"name","productName","version","main","build"});
    unmapped(pr.p,"package.json",field(pkg,"build"),"build.",{"appId"});
  }
  Backend b;
  if (stub) {
    b=backend(pr,module);
    for (auto &c:b.rust.commands) {
      if (c.op.empty()) { pr.p.note(c.file,c.line,c.name,"No valid operation name; no stub."); continue; }
      pr.p.ops.emplace(c.name,c.op);
      pr.p.note(c.file,c.line,c.name,"Stub for operation "+c.op+" in tureen-port; port its body.");
    }
  }
  std::map<fs::path,std::pair<S,S>> edits;
  for (auto &path:pr.files) {
    if (!oneof(path.extension().string(),{".js",".jsx",".ts",".tsx",".mts",".cts",".mjs",".cjs"}) && path!=main) {
      if (oneof(path.extension().string(),{".vue",".svelte",".html",".astro"}))
        pr.p.note(path.generic_string(),0,"embedded scripts","Inspect manually; component markup is not parsed.");
      continue;
    }
    auto data=pr.read(path);
    auto after=migration::source(pr.p,path.generic_string(),data,from=="tauri",path==main);
    if (after!=data) edits.emplace(path,std::make_pair(std::move(data),std::move(after)));
  }
  if (pr.p.windows.items().empty()) {
    pr.p.windows.push(record({{"label",str("main")}}));
    pr.p.note("",0,"windows","Provisional main window; verify the entry page.");
  }
  manifest.set("app",std::move(app));
  manifest.set("windows",std::move(pr.p.windows));
  manifest.set("capabilities",std::move(pr.p.caps));
  S config=json::write(manifest)+"\n",error;
  if (!parse_manifest(config,error)) throw std::runtime_error(error);
  edits["tureen.json"]={"",config};
  if (stub) {
    if (fs::exists(fs::symlink_status(pr.root/"tureen-port"))) throw std::runtime_error("refusing to overwrite tureen-port");
    auto files=migration::stubs(b.module,b.rust.commands);
    if (files.empty()) pr.p.note("",0,"tureen-port","No #[tauri::command] functions found; no stubs written.");
    for (auto &f:files) edits[f.first]={"",f.second};
  }
  pr.p.note("",0,"frontend","Review asset root, dependencies and system WebView differences before running the app.");
  V reportData=V::object();
  reportData.set("from",str(from));
  reportData.set("findings",pr.p.findings);
  S md=markdown(pr.p.findings), patch;
  for (auto &e:edits) patch+=diff(e.first.generic_string(),e.second.first,e.second.second);
  if (write) {
    edits["migration-report.json"]={"",json::write(reportData)+"\n"};
    edits["migration-report.md"]={"",md};
    for (auto &e:edits) {
      auto dest=pr.root/e.first;
      if (e.second.first.empty()) {
        if (fs::exists(fs::symlink_status(dest))) throw std::runtime_error("refusing to overwrite "+e.first.generic_string());
      } else if (fs::exists(fs::symlink_status(dest.string()+".migrate-new")) || pr.read(e.first)!=e.second.first)
        throw std::runtime_error("source changed or staging path exists: "+e.first.generic_string());
    }
    for (auto &e:edits) {
      auto dest=pr.root/e.first;
      bool fresh=e.second.first.empty();
      auto tmp=fresh?dest:fs::path(dest.string()+".migrate-new");
      if (fresh && e.first.has_parent_path()) fs::create_directories(dest.parent_path());
      if (!write_file(tmp.string(),e.second.second,true)) throw std::runtime_error("cannot write "+e.first.generic_string());
      if (!fresh) {
        fs::permissions(tmp,fs::status(dest).permissions());
        fs::rename(tmp,dest);
      }
    }
  }
  if (machine) {
    reportData.set("manifest",std::move(manifest));
    reportData.set("diff",str(std::move(patch)));
    reportData.set("markdown",str(std::move(md)));
    print_ok(reportData);
  }
  else std::printf("%s\n%s\n%s",json::write(reportData).c_str(),md.c_str(),patch.c_str());
  return kOk;
}
}  // namespace

int migrate_main(const std::vector<std::string> &argv) {
  S error, usage="tureen migrate --from tauri|electron <dir> [--write] [--json]\n"
                 "       tureen migrate --from tauri <dir> --report [--module <name>] [--json]\n"
                 "       tureen migrate --from tauri <dir> --stubs [--module <name>] [--write] [--json]";
  auto args=parse_args(argv,{"--write","--json","--help","--report","--stubs"},{"--from","--module"},error);
  if (args && args->has("--help")) { std::puts(usage.c_str()); return kOk; }
  bool machine=std::find(argv.begin(),argv.end(),"--json")!=argv.end();
  if (!args || args->positional.size()!=1 || !oneof(args->get("--from").value_or(""),{"tauri","electron"}))
    return report({"E_USAGE",error.empty()?usage:error,usage,kUsage},machine);
  bool port=args->has("--report")||args->has("--stubs");
  S module=args->get("--module").value_or("");
  if (port && *args->get("--from")!="tauri")
    return report({"E_USAGE","--report and --stubs need --from tauri",usage,kUsage},machine);
  if (args->has("--report") && (args->has("--stubs") || args->has("--write")))
    return report({"E_USAGE","--report is read-only: do not combine it with --stubs or --write",usage,kUsage},machine);
  if (args->get("--module") && !port)
    return report({"E_USAGE","--module needs --report or --stubs",usage,kUsage},machine);
  bool valid=!module.empty() && module.size()<=32 && module[0]>='a' && module[0]<='z' && !migration::builtin_module(module);
  for (char c:module) valid=valid && ((c>='a'&&c<='z')||(c>='0'&&c<='9'));
  if (args->get("--module") && !valid)
    return report({"E_USAGE","--module must match [a-z][a-z0-9]{0,31} and not name a built-in module",usage,kUsage},machine);
  try {
    Project pr;
    pr.root=fs::canonical(args->positional[0]);
    if (args->has("--report")) return port_report(pr,module,args->has("--json"));
    return migrate(pr,*args->get("--from"),args->has("--write"),args->has("--json"),args->has("--stubs"),module);
  } catch (const std::exception &e) {
    return report({"E_MIGRATE",e.what(),"Review the project and the migration guide.",kConfig},args->has("--json"));
  }
}
}  // namespace tureen::cli
