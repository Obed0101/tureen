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
    win.set("label",str(val(w,"label","main")));
    for (auto &kv:w.fields()) {
      if (oneof(kv.first,{"width","height","title"})) win.set(kv.first,kv.second);
      else if (kv.first=="url") {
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

int migrate(Project &pr,const S &from,bool write,bool machine) {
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
  S error, usage="tureen migrate --from tauri|electron <dir> [--write] [--json]";
  auto args=parse_args(argv,{"--write","--json","--help"},{"--from"},error);
  if (args && args->has("--help")) { std::puts(usage.c_str()); return kOk; }
  if (!args || args->positional.size()!=1 || !oneof(args->get("--from").value_or(""),{"tauri","electron"}))
    return report({"E_USAGE",error.empty()?usage:error,usage,kUsage},std::find(argv.begin(),argv.end(),"--json")!=argv.end());
  try {
    Project pr;
    pr.root=fs::canonical(args->positional[0]);
    return migrate(pr,*args->get("--from"),args->has("--write"),args->has("--json"));
  } catch (const std::exception &e) {
    return report({"E_MIGRATE",e.what(),"Review the project and the migration guide.",kConfig},args->has("--json"));
  }
}
}  // namespace tureen::cli
