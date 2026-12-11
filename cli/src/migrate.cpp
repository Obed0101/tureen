#include "migrate.h"
#include "common.h"
#include "manifest.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <tuple>

namespace tureen::cli {
namespace {
namespace fs = std::filesystem;
using migration::V;
using migration::Plan;
using migration::Mapping;
using S = std::string;
using Paths = std::set<fs::path>;
V str(S s) { return V::string(std::move(s)); }
V num(size_t n) { return V::number(static_cast<int64_t>(n)); }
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
bool starts(const S &s, const S &p) { return s.rfind(p,0)==0; }
// 1-based line of the first occurrence of `needle`, or 0.
size_t line_of(const S &text, const S &needle) {
  size_t at = needle.empty() ? S::npos : text.find(needle);
  return at==S::npos ? 0 : 1+std::count(text.begin(),text.begin()+static_cast<std::ptrdiff_t>(at),'\n');
}
const char *kSkip[] = {".git","node_modules","target","dist","build",".tureen","tureen-shim","tureen-port",".svelte-kit"};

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
      if (std::find(std::begin(kSkip),std::end(kSkip),name)!=std::end(kSkip)) { it.disable_recursion_pending(); continue; }
      auto status = it->symlink_status();
      if (fs::is_symlink(status))
        p.flag(rel.generic_string(),0,"symbolic link","Not followed; inspect separately.","manual",migration::docs("configuration"));
      else if (fs::is_regular_file(status)) files.insert(rel);
    }
  }
  bool has(const fs::path &f) const { return files.count(f)>0; }
};

// ---- Report rows -----------------------------------------------------------------------------

// Every row has file, line, item, status, note and a documentation link;
// rows that are not implemented also suggest an issue.
struct Analysis {
  V commands=V::array(), invokes=V::array(), events=V::array(), plugins=V::array(), caps=V::array(),
    frontend=V::array(), native=V::array(), project=V::array(), permissions=V::array(), scopes=V::object();
  std::vector<std::pair<const char *, V *>> sections() {
    return {{"commands",&commands},{"invokes",&invokes},{"events",&events},{"plugins",&plugins},
            {"capabilities",&caps},{"frontend",&frontend},{"native",&native},{"project",&project}};
  }
};
const char *anchor_of(const V *section, Analysis &a) {
  if (section==&a.commands) return "commands";
  if (section==&a.invokes) return "invoke-calls";
  if (section==&a.events) return "events";
  if (section==&a.plugins) return "plugins";
  if (section==&a.caps) return "capabilities";
  if (section==&a.frontend) return "frontend-imports";
  if (section==&a.native) return "native-rust";
  return "configuration";
}
void add(Analysis &a, V &section, const S &file, size_t line, const S &item,
         std::initializer_list<std::pair<S,V>> extra, const Mapping &m, const char *anchor = nullptr) {
  V out=record(extra);
  out.set("file",str(file));
  out.set("line",num(line));
  out.set("item",str(item));
  out.set("status",str(m.status));
  if (!m.tureen.empty()) out.set("tureen",str(m.tureen));
  out.set("note",str(m.note));
  out.set("docs",str(migration::docs(anchor?anchor:anchor_of(&section,a))));
  if (m.status=="not-implemented")
    out.set("issue",str("Tauri parity: "+item+" ("+m.note+")"));
  section.push(std::move(out));
}
void project(Analysis &a, const S &file, size_t line, const S &item, const S &status, const S &note,
             const char *anchor = "configuration", const S &tureen = {}) {
  add(a,a.project,file,line,item,{},{status,tureen,note},anchor);
}

bool labels(const V &v) {
  if (!v.is_array() || v.items().empty()) return false;
  // Exact labels or globs ("notepad-*"); the policy matches both.
  for (auto &s:v.items()) {
    S bare=s.is_string()?s.text():S();
    bare.erase(std::remove(bare.begin(),bare.end(),'*'),bare.end());
    if (!s.is_string() || s.text().empty() || (!bare.empty() && !ops::check_format("window-label",bare))) return false;
  }
  return true;
}

// ---- Capabilities -------------------------------------------------------------------------------

// Translates one Tauri capability. Grants that have no Tureen equivalent are
// dropped (never widened); a deny that cannot be translated withholds every
// capability, so that no grant becomes broader than in Tauri.
enum class Cap { kOk, kSkipped, kUnsafe };
Cap capability(Analysis &a, Plan &p, const S &file, const S &text, const V &src) {
  S id=val(src,"identifier");
  size_t at=line_of(text,"\""+id+"\"");
  for (auto &kv:src.fields()) {
    if (oneof(kv.first,{"$schema","identifier","description","windows","permissions","platforms","local"})) continue;
    if (kv.first=="remote" || kv.first=="webviews") {
      project(a,file,at,"capability "+id+": "+kv.first,"not-implemented",
              "Remote origins and webview selectors are not translated; this capability is skipped.","capabilities");
      return Cap::kSkipped;
    }
    project(a,file,at,"capability "+id+": "+kv.first,"manual","Unknown capability key; this capability is skipped.","capabilities");
    return Cap::kSkipped;
  }
  if (src.get("local") && !(field(src,"local").is_bool() && json::write(field(src,"local"))=="true")) {
    project(a,file,at,"capability "+id+": local","manual","Non-local capability; skipped.","capabilities");
    return Cap::kSkipped;
  }
  const V &w=field(src,"windows");
  if (!labels(w) || !ops::check_format("window-label",id) || !field(src,"permissions").is_array()) {
    project(a,file,at,"capability "+id,"manual",
            "Needs an identifier, window labels or globs and a permission list; skipped.","capabilities");
    return Cap::kSkipped;
  }
  V cap=V::object(), perms=V::array(), deny=V::array(), scopes=V::object(), platforms=V::array();
  cap.set("id",str(id));
  if (src.get("description") && field(src,"description").is_string()) cap.set("description",field(src,"description"));
  cap.set("windows",w);
  for (auto &pl:field(src,"platforms").items()) {
    S x=pl.is_string()?pl.text():S();
    std::transform(x.begin(),x.end(),x.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
    if (!oneof(x,{"linux","windows","macos","android","ios"})) {
      project(a,file,at,"capability "+id+": platform "+x,"manual","Unknown platform; skipped.","capabilities");
      return Cap::kSkipped;
    }
    platforms.push(str(x));
  }
  if (!platforms.items().empty()) cap.set("platforms",platforms);
  bool explicit_windows=true;  // a window scope adds nothing to "*"
  for (auto &x:w.items()) explicit_windows=explicit_windows && x.text()!="*";
  for (auto &perm:field(src,"permissions").items()) {
    S pid=perm.is_string()?perm.text():val(perm,"identifier");
    V tmp_perms=V::array(), tmp_scopes=V::object();
    Mapping m=migration::map_permission(perm,tmp_perms,tmp_scopes);
    size_t line=line_of(text,"\""+pid+"\"");
    bool denies=starts(m.tureen,"deny ");
    if (denies) {
      std::istringstream in(m.tureen.substr(5));
      for (S d; in>>d;) deny.push(str(d));
      continue;
    }
    if (pid.find("deny-")!=S::npos && m.status=="manual") {
      project(a,file,line,"deny "+pid,"manual","Untranslated deny: all grants are withheld until it is reviewed.","capabilities");
      return Cap::kUnsafe;
    }
    if (tmp_perms.items().empty()) continue;  // the capabilities section reports it
    for (auto &x:tmp_perms.items()) {
      bool dup=false;
      for (auto &y:perms.items()) dup=dup||y.text()==x.text();
      if (!dup) perms.push(x);
      // Window operations are scoped by label: keep them on the windows of
      // the capability.
      if (starts(x.text(),"window:") && x.text()!="window:read" && explicit_windows && !scopes.get("window"))
        scopes.set("window",record({{"allow",w}}));
    }
    for (auto &sc:tmp_scopes.fields()) {
      V merged=V::object();
      const V *prev=scopes.get(sc.first);
      for (const char *which:{"allow","deny"}) {
        V list=V::array();
        if (prev) for (auto &x:field(*prev,which).items()) list.push(x);
        for (auto &x:field(sc.second,which).items()) list.push(x);
        if (!list.items().empty()) merged.set(which,list);
      }
      V next=V::object();
      for (auto &kv:scopes.fields()) if (kv.first!=sc.first) next.set(kv.first,kv.second);
      next.set(sc.first,merged);
      scopes=std::move(next);
    }
  }
  cap.set("permissions",perms);
  if (!deny.items().empty()) cap.set("deny",deny);
  if (!scopes.fields().empty()) cap.set("scopes",scopes);
  p.caps.push(std::move(cap));
  return Cap::kOk;
}

// ---- tauri.conf.json -----------------------------------------------------------------------------

struct Config {
  fs::path base, conf;
  V cfg;
  bool found=false;
};
Config load_config(Project &pr) {
  Config c;
  c.base = pr.has("src-tauri/tauri.conf.json") || pr.has("src-tauri/Cargo.toml") ? "src-tauri" : "";
  c.conf = c.base/"tauri.conf.json";
  if (pr.has(c.conf)) { c.cfg=pr.object(c.conf); c.found=true; }
  return c;
}

const char *kVite[] = {"vite.config.ts","vite.config.mts","vite.config.js","vite.config.mjs"};
S vite_config(const Project &pr) {
  for (auto *f:kVite) if (pr.has(f)) return f;
  return {};
}

// Tauri window options that Tureen windows do not have.
bool known_window_option(const S &k) {
  return oneof(k,{"decorations","transparent","resizable","fullscreen","alwaysOnTop","alwaysOnBottom","minWidth",
                  "minHeight","maxWidth","maxHeight","center","x","y","visible","skipTaskbar","maximized","minimizable",
                  "maximizable","closable","focus","focused","titleBarStyle","hiddenTitle","shadow","theme",
                  "dragDropEnabled","contentProtected","visibleOnAllWorkspaces","windowEffects","incognito",
                  "additionalBrowserArgs","userAgent","tabbingIdentifier","trafficLightPosition","backgroundColor",
                  "zoomHotkeysEnabled","browserExtensionsEnabled","useHttpsScheme","devtools","parent","acceptFirstMouse",
                  "create","windowClassname","proxyUrl","scrollBarStyle","preventOverflow","allowLinkPreview"});
}

struct Frontend {
  S dist;
  std::vector<S> routes;
  bool vite=false;
};

// Writes app, frontend, windows, security, modules and capabilities.
void tauri(Project &pr, Analysis &a, const Config &c, V &app, V &manifest, Frontend &fe) {
  if (!c.found) throw std::runtime_error("tauri.conf.json or src-tauri/tauri.conf.json not found");
  S file=c.conf.generic_string();
  S text=pr.read(c.conf);
  auto at=[&](const S &key){ return line_of(text,"\""+key+"\""); };
  const V &cfg=c.cfg;
  app=record({{"id",field(cfg,"identifier")},{"name",str(val(cfg,"productName","Migrated app"))},
              {"version",str(val(cfg,"version","0.0.0"))}});
  if (!valid_app_id(val(cfg,"identifier")))
    project(a,file,at("identifier"),"identifier","manual","Not a valid reverse-DNS identifier; fix app.id.");
  auto unmapped=[&](const V &o,const S &prefix,std::initializer_list<S> keys) {
    for (auto &kv:o.fields()) if (!oneof(kv.first,keys))
      project(a,file,at(kv.first),prefix+kv.first,"manual","Not copied; review it against the configuration guide.");
  };
  unmapped(cfg,"",{"$schema","identifier","productName","version","app","build","plugins","bundle","mainBinaryName"});
  if (cfg.get("bundle"))
    project(a,file,at("bundle"),"bundle","partial","Icons, targets and installers: see tureen build and tureen package.",
            "configuration");
  auto &ap=field(cfg,"app"), &sec=field(ap,"security"), &build=field(cfg,"build");
  unmapped(ap,"app.",{"windows","security","withGlobalTauri","trayIcon"});
  if (ap.get("withGlobalTauri") && json::write(field(ap,"withGlobalTauri"))=="true")
    project(a,file,at("withGlobalTauri"),"app.withGlobalTauri","partial",
            "No window.__TAURI__ global: import from @tauri-apps/* so that the shim applies.","frontend-imports");
  if (ap.get("trayIcon"))
    project(a,file,at("trayIcon"),"app.trayIcon","partial","Create the tray from the page with tray.set (TrayIcon.new in the shim).",
            "plugins");
  unmapped(sec,"app.security.",{"csp","capabilities","devCsp","freezePrototype","dangerousDisableAssetCspModification",
                                 "assetProtocol","pattern"});
  // Content security policy. Tureen applies its own default when none is set.
  const V &csp=field(sec,"csp");
  if (csp.is_string() && !csp.text().empty()) {
    manifest.set("security",record({{"csp",csp}}));
    project(a,file,at("csp"),"app.security.csp","mapped","Copied to security.csp. Tauri adds hashes of inline scripts at build "
            "time; Tureen does not, so tureen-shim/postbuild.mjs moves inline scripts to files.","inline-scripts-and-csp");
  } else {
    project(a,file,sec.get("csp")?at("csp"):0,"app.security.csp","partial",
            "Tauri CSP is null or an object: Tureen applies its default CSP (script-src 'self'). postbuild.mjs moves "
            "inline scripts to files; add connect-src or img-src entries to security.csp if the app needs them.",
            "inline-scripts-and-csp");
  }
  if (sec.get("assetProtocol"))
    project(a,file,at("assetProtocol"),"app.security.assetProtocol","not-implemented",
            "No asset protocol for local files: loadFileSrc in the core shim reads them with fs.readFile.","not-implemented");
  // Frontend.
  V frontend=V::object();
  unmapped(build,"build.",{"devUrl","frontendDist","beforeDevCommand","beforeBuildCommand","beforeBundleCommand"});
  S dist=(c.base/val(build,"frontendDist")).lexically_normal().generic_string();
  if (val(build,"frontendDist").empty() || !valid_project_path(dist) || dist=="." ||
      val(build,"frontendDist").find(':')!=S::npos) {
    dist="dist";
    project(a,file,at("frontendDist"),"build.frontendDist","manual",
            "Provisional dist directory; select the built assets, not the project root.");
  }
  fe.dist=dist;
  S vite=vite_config(pr);
  bool pkg=pr.has("package.json");
  if (pkg && !vite.empty()) {
    fe.vite=true;
    frontend.set("root",str("."));
    frontend.set("devServer",str("vite"));
    if (build.get("devUrl") || build.get("beforeDevCommand"))
      project(a,file,at("devUrl"),"build.devUrl","mapped",
              "tureen dev starts Vite itself (frontend.devServer \"vite\"); beforeDevCommand is not needed.");
  } else if (build.get("devUrl") && valid_dev_url(val(build,"devUrl"))) {
    frontend.set("devUrl",field(build,"devUrl"));
    frontend.set("root",str(pkg?".":dist));
    project(a,file,at("devUrl"),"build.devUrl","partial",
            "Copied to frontend.devUrl: start the dev server (beforeDevCommand) yourself before tureen dev.");
  } else {
    frontend.set("root",str(dist));
    if (build.get("devUrl"))
      project(a,file,at("devUrl"),"build.devUrl","manual","Only loopback development URLs are supported.");
  }
  frontend.set("dist",str(dist));
  S before;
  const V &bb=field(build,"beforeBuildCommand");
  if (bb.is_string()) before=bb.text();
  else if (bb.is_object() && val(bb,"cwd").empty()) before=val(bb,"script");
  if (!bb.is_null() && before.empty())
    project(a,file,at("beforeBuildCommand"),"build.beforeBuildCommand","manual",
            "Object with a cwd: write frontend.buildCommand by hand.");
  if (before.find_first_of("\r\n")!=S::npos) before.clear();
  // cmd.exe steps such as "taskkill /F /IM app.exe 2>nul & npm run build":
  // drop the Windows-only steps, keep the others in order.
  if (!before.empty() && before.find_first_of("\"'|;")==S::npos) {
    std::vector<S> steps, kept, dropped;
    for (size_t i=0,j; i<=before.size(); i=j+1) {
      j=before.find('&',i);
      if (j==S::npos) j=before.size();
      S step=before.substr(i,j-i);
      size_t b0=step.find_first_not_of(' '), e0=step.find_last_not_of(' ');
      if (b0!=S::npos) steps.push_back(step.substr(b0,e0-b0+1));
      if (j+1<before.size() && before[j+1]=='&') j++;
    }
    for (auto &st:steps) {
      S word=st.substr(0,st.find(' '));
      for (auto &ch:word) ch=static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
      bool windows=oneof(word,{"taskkill","taskkill.exe","del","rd","rmdir","copy","xcopy","robocopy","cmd","cmd.exe",
                               "powershell","powershell.exe","pwsh","set","start"}) ||
                   st.find(">nul")!=S::npos || st.find("> nul")!=S::npos;
      (windows?dropped:kept).push_back(st);
    }
    if (!dropped.empty() && !kept.empty()) {
      S list;
      before.clear();
      for (auto &st:kept) before+=(before.empty()?"":" && ")+st;
      for (auto &st:dropped) list+=(list.empty()?"":"; ")+st;
      project(a,file,at("beforeBuildCommand"),"build.beforeBuildCommand","partial","Windows-only steps dropped from "
              "frontend.buildCommand: "+list+". Add a POSIX equivalent if the build needs them.","configuration");
    }
  }
  // Windows: labels, titles, sizes and pages.
  bool remote=false;
  if (ap.get("windows") && !field(ap,"windows").is_array()) throw std::runtime_error("app.windows: expected array");
  size_t index=0;
  for (auto &w:field(ap,"windows").items()) {
    if (!w.is_object()) throw std::runtime_error("app.windows: expected window objects");
    // A hidden window other than the first one opens when the page shows it.
    const V *vis=w.get("visible");
    bool deferred=index++>0 && vis && vis->is_bool() && !vis->as_bool();
    V win=V::object();
    S label=val(w,"label","main");
    size_t wl=w.get("label")?at(label):0;
    if (!wl) wl=at("windows");
    if (!ops::check_format("window-label",label)) {
      project(a,file,wl,"window.label: "+label,"manual","Invalid Tureen window label; using main.");
      label="main";
    }
    win.set("label",str(label));
    S url="/";
    for (auto &kv:w.fields()) {
      // Copy only values the manifest accepts; anything else becomes a finding.
      if (kv.first=="title") {
        if (kv.second.is_string() && !kv.second.text().empty() && kv.second.text().size()<=1024) win.set("title",kv.second);
        else project(a,file,wl,"window.title","manual","Empty or invalid title; not copied.");
      } else if (oneof(kv.first,{"width","height"})) {
        auto x=kv.second.is_number()?kv.second.as_int():std::nullopt;
        if (x && *x>=100 && *x<=16384) win.set(kv.first,kv.second);
        else project(a,file,wl,"window."+kv.first,"manual","Size outside 100-16384 or not an integer; not copied.");
      } else if (kv.first=="url") {
        S u=kv.second.is_string()?kv.second.text():S();
        if (u.find("://")!=S::npos || starts(u,"//")) {
          remote=true;
          project(a,file,wl,"window.url: "+u,"manual","Remote page: Tureen windows load packaged pages; no grants migrated.","window-routes");
          continue;
        }
        S path=u, rest;
        size_t q=path.find_first_of("?#");
        if (q!=S::npos) { rest=path.substr(q); path=path.substr(0,q); }
        while (starts(path,"/")) path.erase(0,1);
        if (path.empty() || path=="index.html") url="/"+rest;
        else if (fs::path(path).has_extension()) url="/"+path+rest;
        else {
          // A client-side route: Tureen serves files, with index.html only
          // for paths ending in "/". postbuild.mjs copies the page there.
          while (!path.empty() && path.back()=='/') path.pop_back();
          url="/"+path+"/"+rest;
          fe.routes.push_back("/"+path+"/");
          project(a,file,wl,"window.url: "+u,"partial","Route without a file: buildCommand runs postbuild.mjs --route /"+path+
                  "/ so that the page exists; in tureen dev Vite serves it.","window-routes");
        }
        if (!ops::check_format("app-url",url)) {
          project(a,file,wl,"window.url: "+u,"manual","Not a valid Tureen page URL; using /.","window-routes");
          url="/";
        }
      } else if (kv.first=="visible" && kv.second.is_bool()) {
        if (kv.second.as_bool()) continue;  // the default
        if (deferred)
          project(a,file,wl,"window.visible","partial","Not opened at start: the window shim opens it with window.create "
                  "when the app calls show(); grant window:create with label "+label+" to the window that shows it. "
                  "hide() closes it, so its page state is lost.","hidden-windows");
        else
          project(a,file,wl,"window.visible","partial","The first window opens visible at start; show() focuses it.",
                  "hidden-windows");
      } else if (kv.first!="label") {
        if (known_window_option(kv.first))
          project(a,file,wl,"window."+kv.first,"not-implemented","Tureen windows have label, title, width, height and url only.",
                  "not-implemented");
        else project(a,file,wl,"window."+kv.first,"manual","Unknown window option; not copied.");
      }
    }
    win.set("url",str(url));
    (deferred?pr.p.deferred:pr.p.windows).push(std::move(win));
  }
  S cmd=before;
  S post="node tureen-shim/postbuild.mjs "+dist;
  for (auto &r:fe.routes) post+=" --route "+r;
  cmd+=(cmd.empty()?"":" && ")+post;
  if (cmd.size()<=1024) frontend.set("buildCommand",str(cmd));
  if (!before.empty())
    project(a,file,at("beforeBuildCommand"),"build.beforeBuildCommand","mapped",
            "frontend.buildCommand runs it, then tureen-shim/postbuild.mjs (inline scripts, window routes).","inline-scripts-and-csp");
  manifest.set("frontend",frontend);
  // Plugin configuration.
  auto &plugins=field(cfg,"plugins");
  for (auto &kv:plugins.fields()) {
    size_t pl=at(kv.first);
    if (kv.first=="deep-link") {
      V schemes=V::array();
      bool ok=true;
      for (auto &s:field(field(kv.second,"desktop"),"schemes").items()) {
        S x=s.is_string()?s.text():S();
        ok=ok && !x.empty() && x.size()<=64 && std::isalpha(static_cast<unsigned char>(x[0])) &&
           x.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789+.-")==S::npos;
        schemes.push(str(x));
      }
      if (ok && !schemes.items().empty()) {
        manifest.set("modules",record({{"deeplink",record({{"schemes",schemes}})}}));
        project(a,file,pl,"plugins.deep-link","mapped","Schemes copied to modules.deeplink.schemes.","plugins");
      } else project(a,file,pl,"plugins.deep-link","manual","Declare the schemes in modules.deeplink.schemes.","plugins");
    } else if (kv.first=="updater") {
      project(a,file,pl,"plugins.updater","manual",
              "Set modules.updater.endpoint and modules.updater.pubkeys; Tureen manifests are signed with minisign keys.","plugins");
    } else {
      project(a,file,pl,"plugins."+kv.first,"manual","Plugin configuration is not copied; see the plugin table.","plugins");
    }
  }
  // Capabilities: files in capabilities/ and inline objects; string entries
  // in app.security.capabilities select files by identifier.
  std::set<S> selected;
  std::vector<std::pair<S,V>> inline_caps;
  bool unsafe=false;
  for (auto &x:field(sec,"capabilities").items()) {
    if (x.is_string()) selected.insert(x.text());
    else if (x.is_object()) inline_caps.push_back({file,x});
  }
  std::vector<std::tuple<S,S,V>> sources;
  for (auto &f:pr.files) {
    if (f.parent_path()!=c.base/"capabilities") continue;
    if (f.extension()==".json") sources.emplace_back(f.generic_string(),pr.read(f),pr.object(f));
    else { project(a,f.generic_string(),0,"capability file","manual","Only JSON capability files are read; translate it by hand.","capabilities"); }
  }
  for (auto &ic:inline_caps) sources.emplace_back(ic.first,text,ic.second);
  for (auto &f:pr.files) {
    S name=f.filename().string();
    if (f.parent_path()==c.base && f!=c.conf && starts(name,"tauri.") && f.extension()==".json")
      project(a,f.generic_string(),0,"platform configuration "+name,"manual",
              "Platform overlays are not merged; compare it with tureen.json.");
  }
  for (auto &row:pr.p.findings.items())
    if (val(row,"item")=="symbolic link" && starts(val(row,"file"),(c.base/"capabilities").generic_string())) unsafe=true;
  for (auto &s:sources) {
    S id=val(std::get<2>(s),"identifier");
    if (!selected.empty() && std::get<0>(s)!=file && !selected.count(id)) continue;
    Cap r=capability(a,pr.p,std::get<0>(s),std::get<1>(s),std::get<2>(s));
    if (r==Cap::kUnsafe) unsafe=true;
  }
  if (unsafe || remote) {
    pr.p.caps=V::array();
    project(a,file,0,"capabilities","manual",unsafe?"All grants withheld: an untranslated deny or a linked capability file."
                                                  :"All grants withheld: a window loads a remote page.","capabilities");
  }
}

// ---- Tauri backend and frontend inventory ---------------------------------------------------------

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

Backend backend(Project &pr, Analysis &a, const S &module) {
  Backend b;
  b.base = pr.has("src-tauri/tauri.conf.json") || pr.has("src-tauri/Cargo.toml") ? "src-tauri" : "";
  fs::path cargo = b.base/"Cargo.toml";
  if (pr.has(cargo)) b.package = migration::scan_cargo(pr.read(cargo), b.cargo);
  else pr.p.flag(cargo.generic_string(), 0, "Cargo.toml", "Not found: plugin dependencies are unknown.", "manual",
                 migration::docs("plugins"));
  for (auto &f : pr.files) {
    if (f.extension() != ".rs") continue;
    if (f == b.base/"build.rs") {
      pr.p.flag(f.generic_string(), 0, "build.rs", "Tauri build script: Tureen does not need it.", "n.a.",
                migration::docs("native-rust"));
      continue;
    }
    if (!under(f, b.base/"src")) {
      pr.p.flag(f.generic_string(), 0, "Rust source outside " + (b.base/"src").generic_string(),
                "Not scanned: review workspace crates and other Rust code manually.", "manual", migration::docs("native-rust"));
      continue;
    }
    try {
      migration::scan_rust(f.generic_string(), pr.read(f), b.rust);
    } catch (const std::runtime_error &e) {
      project(a,f.generic_string(),0,"Rust source","manual",S("Not scanned (")+e.what()+"): review it by hand.","native-rust");
    }
  }
  migration::resolve_types(b.rust);
  b.module = module.empty() ? migration::module_from_package(b.package) : module;
  for (auto &c : b.rust.commands) c.op = migration::op_name(b.module, c.name);
  return b;
}

Mapping native_ref(const S &name) {
  if (name == "manage") return {"manual", "", "Keep state in an object owned by the host and captured by handlers, or in TS module state."};
  if (name == "setup") return {"manual", "", "Startup code: run it in a custom host before rt.run(), or from the page on load."};
  if (name == "on_window_event" || name == "on_page_load")
    return {"manual", "", "Use rt.on_window_closed or rt.on_last_window_closed in a custom host; other window events are not implemented."};
  if (name == "on_menu_event") return {"partial", "menu", "Menu clicks arrive as the menu.click event; the menu shim dispatches them to item actions."};
  if (name == "on_tray_icon_event") return {"partial", "tray", "Tray activations arrive as tray.click and tray.menu events; TrayIcon.new in the shim takes action."};
  if (name.find("uri_scheme_protocol") != S::npos)
    return {"not-implemented", "", "Custom URI schemes are not implemented; assets are served from tureen://app."};
  if (name == "invoke_system") return {"not-implemented", "", "The IPC transport is fixed."};
  if (name == "Command::new") return {"partial", "process", "Declare the program in modules.process.commands and call process.run or process.spawn."};
  if (name == "Command::new_sidecar") return {"not-implemented", "", "Sidecars are not implemented; use a declared process command."};
  if (name.rfind("fs::", 0) == 0) return {"partial", "fs", "fs module calls, limited by fs scopes; or std::filesystem in a native operation."};
  if (name == "reqwest") return {"partial", "http", "http.fetch with an http URL scope (fetch in the http shim)."};
  if (name == "rusqlite" || name == "sqlx") return {"not-implemented", "", "The sql module is not implemented; use store, a process command or a native operation."};
  if (name == "keyring") return {"not-implemented", "", "No secrets module; use a native operation or a process command."};
  if (name.rfind("async_runtime::", 0) == 0) return {"manual", "", "Background work: rt.submit in a custom host, or a blocking operation."};
  if (name.rfind("plugin::Builder", 0) == 0) return {"manual", "", "App plugin: port its commands like app commands."};
  return {"manual", "", "Review manually."};
}

Mapping event_mapping(const S &side, const S &kind, const S &name) {
  if (name == "(dynamic)")
    return side == "rust" ? Mapping{"manual", "", "Event name is not a literal: check it against the event-name format."}
                          : Mapping{"partial", "tureen-shim/event.ts", "Event name is not a literal: the shim passes it on "
                                    "(\"/\" becomes \".\"); other characters outside [A-Za-z0-9_.:-] fail."};
  S renamed = name;
  std::replace(renamed.begin(), renamed.end(), '/', '.');
  bool ok = ops::check_format("event-name", renamed);
  Mapping m;
  if (side == "rust") {
    m = kind == "emit" ? Mapping{"manual", "rt.emit", "Native emit: rt.emit in a custom host, or emit from TS with event.emit."}
                       : Mapping{"manual", "rt.on_event", "Native listener: rt.on_event in a custom host; the page sends with emitToNative."};
  } else {
    const migration::ShimRow *r = migration::shim_row("@tauri-apps/api/event", kind);
    m = r ? Mapping{r->status, "tureen-shim/event.ts", r->note + (r->permission.empty() ? "" : " Grant " + r->permission + ".")}
          : Mapping{"manual", "", "Review manually."};
  }
  if (!ok) {
    if (m.status == "mapped") m.status = "partial";
    m.note += " Rename it: event names allow only letters, digits and _ . : -.";
  } else if (renamed != name) {
    m.note += " Tureen name: " + renamed + (side == "rust" ? " (use it in native code)." : " (the shim renames it).");
  }
  return m;
}

S store_name(const S &path) {
  S base=path.substr(path.find_last_of("/\\")==S::npos?0:path.find_last_of("/\\")+1);
  size_t dot=base.rfind('.');
  if (dot!=S::npos) base=base.substr(0,dot);
  for (char &ch:base) if (!std::isalnum(static_cast<unsigned char>(ch)) && ch!='_' && ch!='-') ch='_';
  if (base.size()>64) base.resize(64);
  return base.empty()?"default":base;
}

bool scripted(const fs::path &f) {
  return oneof(f.extension().string(),{".js",".jsx",".ts",".tsx",".mts",".cts",".mjs",".cjs"});
}
bool component(const fs::path &f) { return oneof(f.extension().string(),{".svelte",".vue",".astro",".html"}); }

// Inline <script> elements without src in HTML pages and their line numbers.
std::vector<size_t> inline_scripts(const S &html) {
  std::vector<size_t> out;
  for (size_t at=html.find("<script"); at!=S::npos; at=html.find("<script",at+7)) {
    size_t end=html.find('>',at);
    if (end==S::npos) break;
    S tag=html.substr(at,end-at);
    std::transform(tag.begin(),tag.end(),tag.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
    if (tag.find(" src")!=S::npos || tag.find("json")!=S::npos || tag.find("importmap")!=S::npos) continue;
    size_t close=html.find("</script",end);
    if (close!=S::npos && html.find_first_not_of(" \t\r\n",end+1)==close) continue;
    out.push_back(1+static_cast<size_t>(std::count(html.begin(),html.begin()+static_cast<std::ptrdiff_t>(at),'\n')));
  }
  return out;
}

void analyze(Project &pr, Analysis &a, Backend &b, bool aliased) {
  std::map<S, std::set<S>> seen;
  std::map<S, std::pair<S,size_t>> where;
  for (auto &c : b.cargo) {
    seen[c.name].insert("Cargo.toml");
    if (!where.count(c.name)) where[c.name]={(b.base/"Cargo.toml").generic_string(),c.line};
  }
  std::set<S> registered;
  for (auto &r : b.rust.refs) {
    if (r.kind == "plugin") { seen[r.name].insert("rust"); if (!where.count(r.name)) where[r.name]={r.file,r.line}; }
    if (r.kind == "register") registered.insert(r.name);
  }
  fs::path conf = b.base/"tauri.conf.json";
  if (pr.has(conf)) {
    V cfg = pr.object(conf);
    for (auto &kv : field(cfg, "plugins").fields()) seen[kv.first].insert("tauri.conf.json");
  }
  std::set<S> stores;
  for (auto &f : pr.files) {
    bool js=scripted(f), comp=component(f);
    if (!js && !comp) continue;
    S gf=f.generic_string();
    std::vector<migration::JsImport> imports;
    std::vector<migration::JsCall> calls;
    S text;
    try {
      text=pr.read(f);
      migration::scan_js(comp?migration::script_blocks(text):text, imports, calls);
    } catch (const std::runtime_error &e) {
      project(a,gf,0,"source file","manual",S("Not scanned (")+e.what()+"): review its @tauri-apps imports by hand.",
              "frontend-imports");
      continue;
    }
    if (f.extension()==".html")
      for (size_t line:inline_scripts(text))
        project(a,gf,line,"inline <script>","partial",
                "The Tureen CSP has script-src 'self': tureen-shim/postbuild.mjs moves inline scripts of built pages to files.",
                "inline-scripts-and-csp");
    for (auto &im : imports) {
      if (im.module.rfind("@tauri-apps/plugin-", 0) == 0) {
        S name=im.module.substr(19);
        seen[name].insert("frontend");
        if (!where.count(name)) where[name]={gf,im.line};
      }
      if (im.module.rfind("@tauri-apps/",0)!=0) continue;
      for (auto &name : im.names) {
        Mapping m=migration::map_frontend(im.module, name == "default" || name == "(dynamic)" ? "*" : name);
        if (!aliased && m.status!="not-implemented") m.note+=" Needs the @tauri-apps alias to tureen-shim (see vite-aliases).";
        add(a,a.frontend,gf,im.line,im.module+" "+name,{{"module",str(im.module)},{"name",str(name)}},m);
      }
    }
    for (auto &c : calls) {
      if (c.callee == "invoke") {
        Mapping m{"manual", "", "No #[tauri::command] with this name was found."};
        if (c.first.empty()) m.note = "Command name is not a literal: every possible command needs an entry in tureen-shim/commands.ts.";
        else if (c.first.rfind("plugin:", 0) == 0) m.note = "Direct call of a plugin command: use the matching shim or SDK module.";
        for (auto &cmd : b.rust.commands)
          if (!cmd.op.empty() && cmd.op == c.first)
            m = {"mapped", cmd.op, "Calls operation " + cmd.op + " (tureen-port, from --stubs)."};
        for (auto &cmd : b.rust.commands)
          if (cmd.name == c.first)
            m = {"mapped", "tureen-shim/commands.ts", "The shim invoke calls the " + cmd.name + " entry of tureen-shim/commands.ts"
                 + (cmd.op.empty() ? S(".") : " (or operation " + cmd.op + " with --stubs).")};
        S cmd=c.first.empty() ? "(dynamic)" : c.first;
        add(a,a.invokes,gf,c.line,"invoke "+cmd,{{"command",str(cmd)}},m);
      } else if (c.callee == "store") {
        S name=store_name(c.first);
        if (stores.insert(name).second)
          project(a,gf,c.line,"store "+c.first,"partial","Tureen store \""+name+"\"; data saved by the Tauri app is not imported. "
                  "Grant store:read and store:write.","plugins","store");
      } else if (c.callee == "__TAURI__") {
        project(a,gf,c.line,"window.__TAURI__","manual","Global Tauri access: import from @tauri-apps/* instead, so that the shim applies.",
                "frontend-imports");
      } else {
        S kind = c.callee == "emitTo" ? "emit" : c.callee;
        S name = c.callee == "emitTo" ? c.second : c.first;
        if (name.empty()) name = "(dynamic)";
        add(a,a.events,gf,c.line,c.callee+" "+name,{{"side",str("frontend")},{"kind",str(c.callee)},{"name",str(name)}},
            event_mapping("frontend", c.callee=="emitTo"?"emitTo":kind, name));
      }
    }
  }
  for (auto &kv : seen) {
    V from = V::array();
    for (auto &x : kv.second) from.push(str(x));
    auto w=where.count(kv.first)?where[kv.first]:std::make_pair((b.base/"tauri.conf.json").generic_string(),size_t(0));
    add(a,a.plugins,w.first,w.second,"plugin "+kv.first,{{"name",str(kv.first)},{"sources",from}},migration::map_plugin(kv.first));
  }
  std::set<S> found;
  for (auto &c : b.rust.commands) {
    found.insert(c.name);
    V params = V::array();
    S note = "Port the body to the " + c.name + " entry of tureen-shim/commands.ts (TS over @tureen/api), a declared "
             "process command or a native operation (--stubs).";
    for (auto &p : c.params) {
      V x = record({{"name", str(p.name)}, {"js", str(p.js)}, {"type", str(p.type)}});
      if (!p.injected.empty()) x.set("injected", str(p.injected));
      if (p.injected == "Channel") note += " Channel parameter: no channels; use events or a stream.";
      params.push(std::move(x));
    }
    if (!registered.count(c.name)) note += " Not listed in generate_handler!.";
    if (c.op.empty()) note += " No valid operation name: rename it for --stubs.";
    add(a,a.commands,c.file,c.line,"command "+c.name,{{"name", str(c.name)}, {"op", str(c.op)},
        {"async", V::boolean(c.async)}, {"signature", str(c.signature)}, {"params", params}, {"result", c.result}},
        {"manual", c.op, note});
  }
  for (auto &r : b.rust.refs) {
    if (r.kind == "register" && !found.count(r.name))
      add(a,a.commands,r.file,r.line,"command "+r.name,{{"name", str(r.name)}},
          {"manual", "", "Registered in generate_handler! but its #[tauri::command] was not found (macro, path or other crate)."});
    else if (r.kind == "emit" || r.kind == "listen")
      add(a,a.events,r.file,r.line,r.detail+" "+r.name,{{"side", str("rust")}, {"kind", str(r.detail)}, {"name", str(r.name)}},
          event_mapping("rust", r.kind, r.name));
    else if (r.kind == "native")
      add(a,a.native,r.file,r.line,r.name,{{"name", str(r.name)}},native_ref(r.name));
  }
  for (auto &f : pr.files) {
    if (f.parent_path() != b.base/"capabilities" || f.extension() != ".json") continue;
    S text=pr.read(f);
    V cap = pr.object(f);
    for (auto &perm : field(cap, "permissions").items()) {
      S id = perm.is_string() ? perm.text() : val(perm, "identifier");
      add(a,a.caps,f.generic_string(),line_of(text,"\""+id+"\""),"permission "+id,{{"permission",str(id)}},
          migration::map_permission(perm, a.permissions, a.scopes));
    }
  }
  if (pr.has(conf)) {
    S text=pr.read(conf);
    V cfg=pr.object(conf);
    for (auto &x:field(field(field(cfg,"app"),"security"),"capabilities").items()) {
      if (!x.is_object()) continue;
      for (auto &perm : field(x, "permissions").items()) {
        S id = perm.is_string() ? perm.text() : val(perm, "identifier");
        add(a,a.caps,conf.generic_string(),line_of(text,"\""+id+"\""),"permission "+id,{{"permission",str(id)}},
            migration::map_permission(perm, a.permissions, a.scopes));
      }
    }
  }
  // Frameworks that route on the client: there is no single-page-app
  // fallback in the Tureen asset server.
  if (pr.has("package.json")) {
    S pkg=pr.read("package.json");
    for (const char *dep:{"\"vue-router\"","\"react-router\"","\"react-router-dom\"","\"@tanstack/react-router\"",
                          "\"@tanstack/vue-router\"","\"svelte-spa-router\"","\"@solidjs/router\"","\"@sveltejs/kit\"",
                          "\"@angular/router\"","\"wouter\""})
      if (size_t line=line_of(pkg,dep))
        project(a,"package.json",line,S("client-side router ")+dep,"partial",
                "No single-page-app fallback: reloading /some/route returns 404 unless the page exists. Use hash history, "
                "or pass each route to postbuild.mjs --route so that dist/<route>/index.html exists.","window-routes");
  }
}

void summarize(Analysis &a, V &out) {
  std::map<S, size_t> counts;
  V gaps = V::array();
  for (auto &[name, section] : a.sections()) {
    for (auto &x : section->items()) {
      S st = val(x, "status");
      counts[st]++;
      if (st == "not-implemented")
        gaps.push(record({{"item", str(val(x,"item"))}, {"file", str(val(x, "file"))}, {"line", field(x,"line")},
                          {"note", str(val(x, "note"))}, {"issue", str(val(x,"issue"))}, {"docs", str(val(x,"docs"))}}));
    }
  }
  V summary = V::object();
  for (const char *st : {"mapped", "partial", "manual", "not-implemented", "n.a."}) summary.set(st, num(counts[st]));
  out.set("summary", summary);
  for (auto &[name, section] : a.sections()) out.set(name, *section);
  out.set("suggested", record({{"permissions", a.permissions}, {"scopes", a.scopes}}));
  out.set("gaps", gaps);
}

S clean(S line) {
  for (char &c : line) if (static_cast<unsigned char>(c) < 32) c = ' ';
  return line;
}
S row_text(const V &x) {
  S line = val(x, "status") + " " + val(x, "file") + ":" + field(x, "line").text() + " " + val(x, "item");
  if (x.get("tureen")) line += " -> " + val(x, "tureen");
  line += " — " + val(x, "note");
  if (x.get("docs")) line += " [" + val(x, "docs") + "]";
  return clean(line);
}

int port_report(Project &pr, const S &module, bool machine) {
  pr.inventory();
  Analysis a;
  Config c=load_config(pr);
  V app=V::object(), manifest=V::object();
  Frontend fe;
  if (c.found) tauri(pr,a,c,app,manifest,fe);
  Backend b = backend(pr, a, module);
  analyze(pr,a,b,fe.vite);
  V out = V::object();
  out.set("from", str("tauri"));
  out.set("package", str(b.package));
  out.set("module", str(b.module));
  summarize(a,out);
  out.set("findings", pr.p.findings);
  if (machine) { print_ok(out); return kOk; }
  S text = "# Tauri port report\n\nModule for app operations: " + b.module + "\n\n";
  for (const char *st : {"mapped", "partial", "manual", "not-implemented", "n.a."})
    text += "    " + S(st) + ": " + field(field(out,"summary"),S(st)).text() + "\n";
  static const std::pair<const char *, const char *> titles[] = {
      {"commands","Commands"},{"invokes","Invoke calls"},{"events","Events"},{"plugins","Plugins"},{"capabilities","Capabilities"},
      {"frontend","Frontend imports"},{"native","Native Rust"},{"project","Project and configuration"}};
  for (auto &[key, title] : titles) {
    const S name=key;
    const V &list=field(out,name);
    if (list.items().empty()) continue;
    text += S("\n## ") + title + "\n\n";
    for (auto &x : list.items()) text += "    " + row_text(x) + "\n";
  }
  if (!pr.p.findings.items().empty()) text += "\n## Notes\n\n";
  for (auto &r : pr.p.findings.items())
    text += "    " + clean(val(r, "file") + ":" + field(r, "line").text() + " " + val(r, "item") + " — " + val(r, "action")) + "\n";
  std::fputs(text.c_str(), stdout);
  return kOk;
}

S markdown(const V &rows) {
  S md="# Migration report\n\nLines with 0 refer to the configuration or file as a whole. Each row ends with a link to\n"
       "the migration guide.\n";
  for (const char *st:{"not-implemented","manual","partial","mapped","n.a."}) {
    S part;
    for (auto &r:rows.items()) {
      if (val(r,"status")!=st) continue;
      // Indented code blocks keep arbitrary project text inert in Markdown.
      S text=val(r,"status")+" "+val(r,"file")+":"+field(r,"line").text()+" "+val(r,"item")+" — "+val(r,"action");
      if (r.get("docs")) text+=" ["+val(r,"docs")+"]";
      part+="    "+clean(text)+"\n";
    }
    if (!part.empty()) md+="\n## "+S(st)+"\n\n"+part;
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

S config_ts(const V &windows, const V &deferred) {
  S out="// Written by `tureen migrate` from tauri.conf.json: the windows of the app,\n"
        "// so that shims can tell which window a page is in before window.getInfo answers.\n"
        "// Hidden windows are not in tureen.json: show() opens them with window.create.\n"
        "export const windows: { label: string; url?: string; title?: string; width?: number; height?: number;\n"
        "  hidden?: boolean }[] = [\n";
  for (auto &w:windows.items())
    out+="  { label: "+json::write(field(w,"label"))+", url: "+json::write(field(w,"url"))+" },\n";
  for (auto &w:deferred.items()) {
    out+="  { label: "+json::write(field(w,"label"))+", url: "+json::write(field(w,"url"));
    for (const char *k:{"title","width","height"})
      if (w.get(k)) out+=S(", ")+k+": "+json::write(field(w,k));
    out+=", hidden: true },\n";
  }
  return out+"];\n";
}

// Findings of a Tauri migration: every report row, with its action and link.
void rows_to_findings(Analysis &a, Plan &p) {
  for (auto &[name, section] : a.sections())
    for (auto &x : section->items()) {
      S action=val(x,"note");
      if (x.get("tureen")) action="Tureen: "+val(x,"tureen")+". "+action;
      if (x.get("issue")) action+=" Suggested issue: "+val(x,"issue");
      auto line=field(x,"line").as_int();
      p.flag(val(x,"file"),line?static_cast<size_t>(*line):0,val(x,"item"),action,val(x,"status"),val(x,"docs"));
    }
}

int migrate(Project &pr,const S &from,bool write,bool machine,bool stub,const S &module) {
  pr.inventory();
  V manifest=V::object(), app=V::object();
  S main;
  Analysis a;
  Backend b;
  Frontend fe;
  std::map<fs::path,std::pair<S,S>> edits;
  std::map<S,S> shims;
  bool tauri_app=from=="tauri";
  if (tauri_app) {
    Config c=load_config(pr);
    tauri(pr,a,c,app,manifest,fe);
    b=backend(pr,a,module);
    if (stub) {
      for (auto &cmd:b.rust.commands) {
        if (cmd.op.empty()) { pr.p.flag(cmd.file,cmd.line,cmd.name,"No valid operation name; no stub.","manual",migration::docs("commands")); continue; }
        pr.p.ops.emplace(cmd.name,cmd.op);
        pr.p.note(cmd.file,cmd.line,cmd.name,"Stub for operation "+cmd.op+" in tureen-port; port its body.");
      }
    }
    // Vite: alias @tauri-apps/* to the shims instead of rewriting imports.
    S vite=vite_config(pr);
    if (fe.vite) {
      S before=pr.read(vite), after, why;
      if (migration::patch_vite(before,"./tureen-shim/vite.mjs",after,why)) {
        edits[vite]={before,after};
        pr.p.aliased=true;
        project(a,vite,0,"Vite aliases","mapped","Wrapped in withTureenShim: @tauri-apps/* resolves to tureen-shim/.","vite-aliases");
      } else {
        project(a,vite,0,"Vite aliases","manual","Not patched ("+why+"): wrap the exported config in withTureenShim from "
                "./tureen-shim/vite.mjs.","vite-aliases");
      }
    } else {
      project(a,"",0,"bundler aliases","manual","No Vite config at the project root: imports of @tauri-apps/api/core invoke "
              "are rewritten where safe; point @tauri-apps/* at tureen-shim/*.ts in your bundler for the rest.","vite-aliases");
    }
    analyze(pr,a,b,pr.p.aliased);
    shims=migration::shim_files();
    shims["config.ts"]=config_ts(pr.p.windows,pr.p.deferred);
    shims["commands.ts"]=migration::commands_ts(b.rust.commands,stub);
  } else {
    auto pkg=pr.object("package.json");
    manifest.set("frontend",record({{"root",str("dist")},{"dist",str("dist")}}));
    main=fs::path(val(pkg,"main","index.js")).lexically_normal().generic_string();
    S id=val(field(pkg,"build"),"appId");
    if (!valid_app_id(id)) { id="dev.tureen.migrated"; pr.p.note("package.json",0,"app.id","Replace the provisional reverse-DNS identifier."); }
    app=record({{"id",str(id)},{"name",str(val(pkg,"productName",val(pkg,"name","Migrated app")))},
                {"version",str(val(pkg,"version","0.0.0"))}});
    pr.p.note(main,0,"Node main process","No direct equivalent. Port to SDK operations, a native plugin or a sidecar.");
    if (!pr.has(main)) pr.p.note("package.json",0,"main: "+main,"Entry not found in inspected source.");
    for (auto &kv:pkg.fields()) if (!oneof(kv.first,{"name","productName","version","main","build"}))
      pr.p.note("package.json",0,kv.first,"Review manually; not copied.");
    for (auto &kv:field(pkg,"build").fields()) if (kv.first!="appId")
      pr.p.note("package.json",0,"build."+kv.first,"Review manually; not copied.");
  }
  // Source rewriting: Electron, and Tauri projects without a bundler alias.
  if (!tauri_app || !pr.p.aliased) {
    Plan scratch;
    Plan &target=tauri_app?scratch:pr.p;
    scratch.ops=pr.p.ops;
    for (auto &path:pr.files) {
      if (!scripted(path) && path!=main) {
        if (!tauri_app && component(path))
          pr.p.note(path.generic_string(),0,"embedded scripts","Inspect manually; component markup is not parsed.");
        continue;
      }
      S data;
      try { data=pr.read(path); } catch (const std::runtime_error &) { continue; }
      auto after=migration::source(target,path.generic_string(),data,tauri_app,path==main);
      if (after!=data) edits.emplace(path,std::make_pair(std::move(data),std::move(after)));
    }
    if (target.windows.items().size()>pr.p.windows.items().size()) pr.p.windows=target.windows;
  }
  if (pr.p.windows.items().empty()) {
    pr.p.windows.push(record({{"label",str("main")},{"url",str("/")}}));
    if (tauri_app) { project(a,"",0,"windows","manual","Provisional main window; verify the entry page.","window-routes");
                     shims["config.ts"]=config_ts(pr.p.windows,pr.p.deferred); }
    else pr.p.note("",0,"windows","Provisional main window; verify the entry page.");
  }
  manifest.set("app",std::move(app));
  manifest.set("windows",pr.p.windows);
  // Grants: drop a capability the manifest rejects instead of failing.
  V caps=V::array();
  for (auto &cap:pr.p.caps.items()) {
    V trial=V::object();
    for (auto &kv:manifest.fields()) trial.set(kv.first,kv.second);
    V one=caps;
    one.push(cap);
    trial.set("capabilities",one);
    S error;
    if (parse_manifest(json::write(trial),error)) caps.push(cap);
    else if (tauri_app) project(a,"",0,"capability "+val(cap,"id"),"manual","Rejected by the manifest ("+error+"); not copied.","capabilities");
  }
  manifest.set("capabilities",caps);
  S config=json::write(manifest)+"\n",error;
  if (!parse_manifest(config,error)) throw std::runtime_error(error);
  edits["tureen.json"]={"",config};
  if (stub) {
    if (fs::exists(fs::symlink_status(pr.root/"tureen-port"))) throw std::runtime_error("refusing to overwrite tureen-port");
    auto files=migration::stubs(b.module,b.rust.commands);
    if (files.empty()) pr.p.note("",0,"tureen-port","No #[tauri::command] functions found; no stubs written.");
    for (auto &f:files) edits[f.first]={"",f.second};
  }
  size_t quiet=0;
  if (tauri_app) {
    if (fs::exists(fs::symlink_status(pr.root/"tureen-shim"))) throw std::runtime_error("refusing to overwrite tureen-shim");
    for (auto &f:shims) edits[fs::path("tureen-shim")/f.first]={"",f.second};
    quiet=shims.size()-2;
    pr.p.note("tureen-shim",0,"tureen-shim/","Tauri compatibility shims ("+std::to_string(shims.size())+
              " files, including a copy of the SDK in sdk/).",true);
    rows_to_findings(a,pr.p);
  } else pr.p.note("",0,"frontend","Review asset root, dependencies and system WebView differences before running the app.");
  V reportData=V::object();
  reportData.set("from",str(from));
  if (tauri_app) summarize(a,reportData);
  reportData.set("findings",pr.p.findings);
  S md=markdown(pr.p.findings), patch;
  for (auto &e:edits) {
    S name=e.first.generic_string();
    // The static shim files are listed once instead of in the diff.
    if (quiet && starts(name,"tureen-shim/") && name!="tureen-shim/config.ts" && name!="tureen-shim/commands.ts") continue;
    patch+=diff(name,e.second.first,e.second.second);
  }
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

// ---- --check ------------------------------------------------------------------------------------

// Verifies a migrated project: the manifest, the shims, the bundler alias,
// the build step and every command and frontend call. Read-only.
int check(Project &pr, const S &module, bool machine) {
  pr.inventory();
  V pending=V::array(), notes=V::array();
  auto miss=[&](const S &file,size_t line,const S &item,const S &action,const S &anchor) {
    pending.push(record({{"file",str(file)},{"line",num(line)},{"item",str(item)},{"action",str(action)},
                         {"docs",str(migration::docs(anchor))}}));
  };
  // tureen.json
  std::optional<Manifest> m;
  if (!pr.has("tureen.json")) miss("tureen.json",0,"tureen.json","Missing: run tureen migrate --from tauri --write.","configuration");
  else {
    S error;
    m=parse_manifest(pr.read("tureen.json"),error);
    if (!m) miss("tureen.json",0,"tureen.json","Invalid: "+error,"configuration");
  }
  // tureen-shim/: present and the same version as this CLI. inventory()
  // skips the directory, so read it here.
  auto shims=migration::shim_files();
  fs::path dir=pr.root/"tureen-shim";
  if (!fs::is_directory(fs::symlink_status(dir))) miss("tureen-shim",0,"tureen-shim/","Missing: run tureen migrate --write.","vite-aliases");
  else {
    for (auto &f:shims) {
      if (f.first=="config.ts" || f.first=="commands.ts") continue;
      auto data=fs::is_regular_file(fs::symlink_status(dir/f.first))?read_file((dir/f.first).string(),1u<<20):std::nullopt;
      if (!data) miss("tureen-shim/"+f.first,0,"shim file","Missing: copy it from a fresh tureen migrate run.","vite-aliases");
      else if (*data!=f.second)
        notes.push(str("tureen-shim/"+f.first+" differs from the shim of this CLI (edited, or written by another version)."));
    }
    auto cmds=read_file((dir/"commands.ts").string(),8u<<20);
    if (!cmds) miss("tureen-shim/commands.ts",0,"commands.ts","Missing.","commands");
    else {
      std::istringstream in(*cmds);
      size_t n=0;
      for (S line; std::getline(in,line);) {
        n++;
        size_t at=line.find(": (args) => notPorted(");
        if (at!=S::npos) {
          S name=line.substr(0,at);
          name.erase(0,name.find_first_not_of(' '));
          if (name.size()>=2 && name.front()=='"' && name.back()=='"') name=name.substr(1,name.size()-2);
          miss("tureen-shim/commands.ts",n,"command "+name,"Not ported: write its body over @tureen/api, or map it to a native operation.","commands");
        }
      }
    }
  }
  // Bundler alias and build step.
  S vite=vite_config(pr);
  if (!vite.empty()) {
    S text=pr.read(vite);
    if (text.find("withTureenShim")==S::npos)
      miss(vite,0,"Vite aliases","Wrap the exported config in withTureenShim from ./tureen-shim/vite.mjs.","vite-aliases");
  }
  if (m && m->frontend.build_command.find("tureen-shim/postbuild.mjs")==S::npos)
    miss("tureen.json",0,"frontend.buildCommand","Append && node tureen-shim/postbuild.mjs <dist> so that inline scripts and "
         "window routes work.","inline-scripts-and-csp");
  // Calls that still need work: the same analysis as --report, frontend side.
  Analysis a;
  Backend b=backend(pr,a,module);
  analyze(pr,a,b,!vite.empty());
  for (V *section:{&a.frontend,&a.invokes,&a.events,&a.project}) {
    for (auto &x:section->items()) {
      S st=val(x,"status");
      if (st!="manual" && st!="not-implemented") continue;
      if (section==&a.events && val(x,"side")=="rust") continue;
      auto line=field(x,"line").as_int();
      if (st=="not-implemented")
        notes.push(str(val(x,"file")+":"+field(x,"line").text()+" "+val(x,"item")+": not implemented in Tureen. "+val(x,"note")));
      else pending.push(record({{"file",str(val(x,"file"))},{"line",num(line?static_cast<size_t>(*line):0)},
                                {"item",str(val(x,"item"))},{"action",str(val(x,"note"))},{"docs",str(val(x,"docs"))}}));
    }
  }
  if (vite.empty()) {
    std::set<S> files;
    for (auto &x:a.frontend.items())
      if (files.insert(val(x,"file")).second)
        miss(val(x,"file"),static_cast<size_t>(field(x,"line").as_int().value_or(0)),"import "+val(x,"module"),
             "No bundler alias to tureen-shim: alias @tauri-apps/* to tureen-shim/*.ts, or replace the import.","vite-aliases");
  }
  bool ok=pending.items().empty();
  if (machine) {
    V out=V::object();
    out.set("ok",V::boolean(ok));
    out.set("pending",pending);
    out.set("notImplemented",notes);
    std::puts(json::write(out).c_str());
  } else {
    S text=ok?"tureen migrate --check: nothing pending.\n":"tureen migrate --check: "+std::to_string(pending.items().size())+" pending.\n";
    for (auto &x:pending.items())
      text+="  "+clean(val(x,"file")+":"+field(x,"line").text()+" "+val(x,"item")+" — "+val(x,"action")+" ["+val(x,"docs")+"]")+"\n";
    if (!notes.items().empty()) text+="Not implemented in Tureen (calls fail or do nothing):\n";
    for (auto &x:notes.items()) text+="  "+clean(x.text())+"\n";
    std::fputs(text.c_str(),stdout);
  }
  return ok?kOk:kFailure;
}
}  // namespace

int migrate_main(const std::vector<std::string> &argv) {
  S error, usage="tureen migrate --from tauri|electron <dir> [--write] [--json]\n"
                 "       tureen migrate --from tauri <dir> --report [--module <name>] [--json]\n"
                 "       tureen migrate --from tauri <dir> --stubs [--module <name>] [--write] [--json]\n"
                 "       tureen migrate --from tauri <dir> --check [--json]";
  auto args=parse_args(argv,{"--write","--json","--help","--report","--stubs","--check"},{"--from","--module"},error);
  if (args && args->has("--help")) { std::puts(usage.c_str()); return kOk; }
  bool machine=std::find(argv.begin(),argv.end(),"--json")!=argv.end();
  if (!args || args->positional.size()!=1 || !oneof(args->get("--from").value_or(""),{"tauri","electron"}))
    return report({"E_USAGE",error.empty()?usage:error,usage,kUsage},machine);
  bool port=args->has("--report")||args->has("--stubs");
  S module=args->get("--module").value_or("");
  if ((port || args->has("--check")) && *args->get("--from")!="tauri")
    return report({"E_USAGE","--report, --stubs and --check need --from tauri",usage,kUsage},machine);
  if (args->has("--report") && (args->has("--stubs") || args->has("--write")))
    return report({"E_USAGE","--report is read-only: do not combine it with --stubs or --write",usage,kUsage},machine);
  if (args->has("--check") && (port || args->has("--write")))
    return report({"E_USAGE","--check is read-only: do not combine it with --report, --stubs or --write",usage,kUsage},machine);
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
    if (args->has("--check")) return check(pr,module,args->has("--json"));
    return migrate(pr,*args->get("--from"),args->has("--write"),args->has("--json"),args->has("--stubs"),module);
  } catch (const std::exception &e) {
    return report({"E_MIGRATE",e.what(),"Review the project and the migration guide.",kConfig},args->has("--json"));
  }
}
}  // namespace tureen::cli
