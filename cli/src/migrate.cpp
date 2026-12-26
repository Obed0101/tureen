#include "migrate.h"
#include "common.h"
#include "manifest.h"

#include <algorithm>
#include <array>
#include <initializer_list>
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
constexpr std::array kSkip = {".git","node_modules","target","dist","build",".tureen","tureen-shim","tureen-port",".svelte-kit"};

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
    if (!data || !json::valid_utf8(*data) || data->find('\0')!=S::npos)
      throw std::runtime_error(path.generic_string()+": unreadable, non-text or project exceeds 32 MiB");
    bytes += data->size();
    if (bytes > (32u<<20))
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

S join_names(const std::vector<S> &names, size_t max = 3) {
  S out;
  for (size_t i = 0; i < names.size() && i < max; i++) out += (i ? ", " : "") + names[i];
  if (names.size() > max) out += " and " + std::to_string(names.size() - max) + " more";
  return out;
}

struct Config {
  fs::path base, conf, sidecar;
  V cfg;
  bool found=false, sidecar_found=false;
};

// json::Value::set appends: replace a field instead of adding a duplicate.
V replace_field(V obj, const S &key, V value) {
  V out = V::object();
  for (auto &f : obj.fields())
    if (f.first != key) out.set(f.first, f.second);
  out.set(key, std::move(value));
  return out;
}

// Reads src-tauri/tauri.sidecar.conf.json and merges its bundle into the
// main config. Only bundle fields are merged: externalBin and resources are
// lists and concatenate; a key the main config does not set is copied; a
// conflicting value keeps the main config and is reported. Other top-level
// keys are not applied, because a sidecar config may also override app or
// build settings that Tureen cannot merge safely.
void merge_sidecar(Project &pr, Analysis &a, Config &c) {
  if (!c.found) return;
  c.sidecar = c.base / "tauri.sidecar.conf.json";
  if (!pr.has(c.sidecar)) return;
  c.sidecar_found = true;
  const S file = c.sidecar.generic_string();
  S text;
  try {
    text = pr.read(c.sidecar);
  } catch (const std::runtime_error &e) {
    project(a, file, 0, "sidecar config", "manual", S("Not merged (") + e.what() + "): review it by hand.", "configuration");
    return;
  }
  auto parsed = json::parse(text);
  if (!parsed.ok() || !parsed.value.is_object()) {
    project(a, file, line_of(text, "bundle"), "sidecar config", "manual",
            "Expected a JSON object; not merged. Only bundle fields can be merged.", "configuration");
    return;
  }
  V extra = std::move(parsed.value);
  const V *side = extra.get("bundle");
  if (!side || !side->is_object()) {
    project(a, file, line_of(text, "bundle"), "sidecar config", "manual",
            "No bundle object; only bundle fields are merged, so nothing was copied.", "configuration");
    return;
  }
  V out = V::object();
  if (const V *main_bundle = c.cfg.get("bundle")) {
    if (!main_bundle->is_object()) {
      project(a, c.conf.generic_string(), 0, "bundle", "manual",
              "Expected an object; the sidecar bundle was not merged.", "configuration");
      return;
    }
    out = *main_bundle;
  }
  std::vector<S> merged, kept, conflicts, ignored;
  for (const auto &kv : side->fields()) {
    const S &key = kv.first;
    const V &v = kv.second;
    const V *cur = out.get(key);
    if (!cur) {
      out.set(key, v);
      merged.push_back(key);
      continue;
    }
    bool lists = (key == "externalBin" || key == "resources") && cur->is_array() && v.is_array();
    if (lists) {
      V list = *cur;
      std::set<S> have;
      for (const auto &x : list.items()) have.insert(json::write(x));
      size_t added = 0;
      for (const auto &x : v.items())
        if (have.insert(json::write(x)).second) {
          list.push(x);
          added++;
        }
      if (added) {
        out = replace_field(std::move(out), key, list);
        merged.push_back(key);
      } else {
        kept.push_back(key);
      }
    } else if (json::write(*cur) == json::write(v)) {
      kept.push_back(key);
    } else {
      conflicts.push_back(key);
    }
  }
  for (const auto &kv : extra.fields())
    if (kv.first != "bundle" && kv.first != "$schema") ignored.push_back(kv.first);
  if (!out.fields().empty()) c.cfg = replace_field(std::move(c.cfg), "bundle", out);
  S note = "Merged bundle fields from \"" + file + "\"";
  if (!merged.empty()) note += ": " + join_names(merged, 8);
  else if (!kept.empty()) note += ": the main config already has " + join_names(kept, 8);
  else note += ": no field changed";
  note += ". Tureen treats the sidecar file as a bundle overlay; only its bundle object is merged.";
  if (!conflicts.empty())
    note += " Kept the tauri.conf.json values for " + join_names(conflicts, 8) + ".";
  if (!ignored.empty())
    note += " Not merged (unrelated overrides): " + join_names(ignored, 8) + ".";
  const char *status = conflicts.empty() && ignored.empty() ? "mapped" : "partial";
  project(a, file, line_of(text, "bundle"), "sidecar config", status, note, "configuration");
}

Config load_config(Project &pr, Analysis &a) {
  Config c;
  c.base = pr.has("src-tauri/tauri.conf.json") || pr.has("src-tauri/Cargo.toml") ? "src-tauri" : "";
  c.conf = c.base/"tauri.conf.json";
  if (pr.has(c.conf)) { c.cfg=pr.object(c.conf); c.found=true; }
  merge_sidecar(pr, a, c);
  return c;
}

// ---- Tauri bundle -----------------------------------------------------------------------------

bool bundle_path_ok(const S &p) { return p != "." && valid_project_path(p); }

// Tauri resolves bundle paths against tauri.conf.json; Tureen against the project root.
S bundle_path(const S &base, const S &value) {
  fs::path p(value);
  if (p.is_absolute()) return value;
  return (base.empty() ? p : fs::path(base)/p).lexically_normal().generic_string();
}

// LSMinimumSystemVersion: one or more dot-separated numbers ("13", "13.0").
bool bundle_version_ok(const S &v) {
  if (v.empty() || v.size() > 16 || v[0] < '0' || v[0] > '9') return false;
  bool after_dot = false;
  for (char c : v) {
    if (c == '.') {
      if (after_dot) return false;
      after_dot = true;
    } else if (c >= '0' && c <= '9') {
      after_dot = false;
    } else {
      return false;
    }
  }
  return !after_dot;
}

bool glob_path(const S &p) { return p.find_first_of("*?[") != S::npos; }

// A Tauri external binary is named <name>-<target-triple>. Only a suffix
// that starts like a Rust target architecture is treated as one, so sidecar
// "video" does not claim "video-tools-aarch64-apple-darwin".
bool triple_suffix(const S &s) {
  static constexpr std::array arch = {"aarch64", "x86_64", "i686", "i586", "arm", "armv7", "thumbv7",
                               "universal", "wasm32", "riscv64", "powerpc64", "s390x", "sparc64",
                               "loongarch64", "mips64"};
  for (const char *a : arch) {
    S p = a;
    if (s.size() > p.size() && s.compare(0, p.size(), p) == 0 && s[p.size()] == '-') return true;
  }
  return false;
}

// Tauri appends <target-triple> to an externalBin name. Files with that
// suffix stand in for the declared path, which does not exist itself.
std::vector<S> target_variants(const Project &pr, const S &path) {
  std::vector<S> out;
  fs::path p(path);
  std::string stem = p.filename().generic_string();
  if (stem.empty()) return out;
  for (const auto &f : pr.files) {
    if (f.parent_path() != p.parent_path()) continue;
    std::string name = f.filename().generic_string();
    if (name.size() > stem.size() + 1 && name.compare(0, stem.size(), stem) == 0 && name[stem.size()] == '-' &&
        triple_suffix(name.substr(stem.size() + 1)))
      out.push_back(f.generic_string());
  }
  std::sort(out.begin(), out.end());
  return out;
}

// Copies the Tauri bundle metadata with a Tureen equivalent and reports every
// field that needs a decision. Paths are project-relative in tureen.json.
void tauri_bundle(Project &pr, Analysis &a, const Config &c, const S &text, V &manifest) {
  if (!c.cfg.get("bundle")) return;
  const V &b = field(c.cfg, "bundle");
  const S file = c.conf.generic_string();
  const S base = c.base.generic_string();
  auto at = [&](const S &key) { return line_of(text, "\"" + key + "\""); };
  if (!b.is_object()) {
    project(a, file, at("bundle"), "bundle", "manual", "Expected an object; no bundle metadata was copied.", "configuration");
    return;
  }
  V out = V::object();
  for (const auto &kv : b.fields()) {
    const S &key = kv.first;
    const V &v = kv.second;
    if (key == "externalBin") {
      if (!v.is_array()) {
        project(a, file, at("externalBin"), "bundle.externalBin", "manual", "Expected an array of paths; not copied.", "configuration");
        continue;
      }
      V list = V::array();
      size_t count = 0;
      for (const auto &item : v.items()) {
        S raw = item.is_string() ? item.text() : S();
        if (raw.empty()) {
          project(a, file, at("externalBin"), "bundle.externalBin", "manual", "Entry is not a string; not copied.", "configuration");
          continue;
        }
        if (glob_path(raw)) {
          project(a, file, at("externalBin"), "bundle.externalBin: " + raw, "manual",
                  "Tauri globs are not expanded; list each executable file.", "configuration");
          continue;
        }
        S p = bundle_path(base, raw);
        if (!bundle_path_ok(p)) {
          project(a, file, at("externalBin"), "bundle.externalBin: " + raw, "manual",
                  "Expected a file inside the project; not copied.", "configuration");
          continue;
        }
        if (count >= 256) {
          project(a, file, at("externalBin"), "bundle.externalBin", "manual",
                  "Tureen accepts at most 256 entries; the rest were not copied.", "configuration");
          break;
        }
        std::error_code ec;
        auto st = fs::symlink_status(pr.root/p, ec);
        if (!ec && fs::is_regular_file(st)) {
          list.push(str(p));
          count++;
          continue;
        }
        std::vector<S> variants = target_variants(pr, p);
        if (!variants.empty()) {
          for (const auto &x : variants) {
            if (count >= 256) break;
            list.push(str(x));
            count++;
          }
          project(a, file, at("externalBin"), "bundle.externalBin: " + raw, "partial",
                  "Tauri appends the target triple: copied " + std::to_string(variants.size()) + " target file(s) (" +
                      join_names(variants) + ") instead of \"" + p + "\". Remove the variants this app does not ship.",
                  "configuration");
          continue;
        }
        list.push(str(p));
        count++;
        project(a, file, at("externalBin"), "bundle.externalBin: " + raw, "manual",
                "File \"" + p + "\" is missing or not a regular file. Create it, or list its <name>-<target-triple> variants.", "configuration");
      }
      if (!list.items().empty()) out.set("externalBin", list);
    } else if (key == "resources") {
      std::vector<std::pair<S, S>> entries;
      if (v.is_array()) {
        for (const auto &x : v.items()) entries.emplace_back(x.is_string() ? x.text() : S(), S());
      } else if (v.is_object()) {
        for (const auto &f : v.fields()) {
          S target = f.second.is_string() ? f.second.text() : S();
          entries.emplace_back(f.first, target);
          if (!target.empty() && target != f.first)
            project(a, file, at("resources"), "bundle.resources: " + f.first, "partial",
                    "Tauri copies it to \"" + target + "\"; Tureen keeps the project-relative path \"" + f.first +
                        "\". Move the file or adjust the code that reads it.",
                    "configuration");
        }
      } else {
        project(a, file, at("resources"), "bundle.resources", "manual", "Expected an array or object; not copied.", "configuration");
        continue;
      }
      V list = V::array();
      size_t count = 0;
      for (const auto &entry : entries) {
        const S &raw = entry.first;
        if (raw.empty()) {
          project(a, file, at("resources"), "bundle.resources", "manual", "Entry is not a string; not copied.", "configuration");
          continue;
        }
        if (glob_path(raw)) {
          project(a, file, at("resources"), "bundle.resources: " + raw, "manual",
                  "Tauri globs are not expanded; list each file or directory.", "configuration");
          continue;
        }
        S p = bundle_path(base, raw);
        if (!bundle_path_ok(p)) {
          project(a, file, at("resources"), "bundle.resources: " + raw, "manual",
                  "Expected a file or directory inside the project; not copied.", "configuration");
          continue;
        }
        if (count >= 256) {
          project(a, file, at("resources"), "bundle.resources", "manual",
                  "Tureen accepts at most 256 entries; the rest were not copied.", "configuration");
          break;
        }
        std::error_code ec;
        auto st = fs::symlink_status(pr.root/p, ec);
        list.push(str(p));
        count++;
        if (ec || !fs::exists(st)) {
          project(a, file, at("resources"), "bundle.resources: " + raw, "manual",
                  "File or directory \"" + p + "\" was not found; `tureen doctor` lists it until it exists.", "configuration");
        } else if (fs::is_symlink(st)) {
          project(a, file, at("resources"), "bundle.resources: " + raw, "manual",
                  "Symbolic links are not copied; replace it with a real file or directory.", "configuration");
        }
      }
      if (!list.items().empty()) out.set("resources", list);
    } else if (key == "icon") {
      std::vector<S> raw;
      if (v.is_string()) raw.push_back(v.text());
      else if (v.is_array()) {
        for (const auto &x : v.items()) {
          if (x.is_string()) raw.push_back(x.text());
          else project(a, file, at("icon"), "bundle.icon", "manual", "Icon entry is not a string; not copied.", "configuration");
        }
      } else {
        project(a, file, at("icon"), "bundle.icon", "manual", "Expected a string or an array; not copied.", "configuration");
        continue;
      }
      S icon;
      std::vector<S> others;
      for (const auto &r : raw) {
        S p = bundle_path(base, r);
        if (!bundle_path_ok(p)) {
          project(a, file, at("icon"), "bundle.icon: " + r, "manual", "Expected a file inside the project; not copied.", "configuration");
          continue;
        }
        bool icns = p.size() > 5 && p.compare(p.size() - 5, 5, ".icns") == 0;
        if (icns && icon.empty()) icon = p;
        else others.push_back(p);
      }
      if (icon.empty()) {
        project(a, file, at("icon"), "bundle.icon", "manual",
                "Tureen writes one .icns into the macOS bundle; none of the Tauri icons is .icns. Convert one and add it to bundle.icon.",
                "configuration");
      } else {
        out.set("icon", str(icon));
        std::error_code ec;
        auto st = fs::symlink_status(pr.root/icon, ec);
        if (ec || !fs::is_regular_file(st))
          project(a, file, at("icon"), "bundle.icon: " + icon, "manual",
                  "File \"" + icon + "\" is missing or not a regular file; `tureen doctor` lists it until it exists.", "configuration");
        if (!others.empty())
          project(a, file, at("icon"), "bundle.icon", "partial",
                  "Only \"" + icon + "\" is copied. Tauri also lists " + join_names(others) +
                      "; convert or remove them for macOS-only packaging.",
                  "configuration");
      }
    } else if (key == "copyright") {
      S s = v.is_string() ? v.text() : S();
      bool ok = !s.empty() && s.size() <= 512;
      for (char ch : s)
        if (ch == '\r' || ch == '\n' || ch == '\0') ok = false;
      if (ok) out.set("copyright", str(s));
      else project(a, file, at("copyright"), "bundle.copyright", "manual",
                   "Expected one line of at most 512 characters; not copied.", "configuration");
    } else if (key == "macOS" || key == "macos") {
      if (!v.is_object()) {
        project(a, file, at(key), "bundle." + key, "manual", "Expected an object; not copied.", "configuration");
        continue;
      }
      V mac = V::object();
      for (const auto &g : v.fields()) {
        if (g.first == "minimumSystemVersion") {
          S s = g.second.is_string() ? g.second.text() : S();
          if (bundle_version_ok(s)) mac.set("minimumSystemVersion", str(s));
          else project(a, file, at("minimumSystemVersion"), "bundle." + key + ".minimumSystemVersion", "manual",
                       "Expected a version such as 13.0; not copied.", "configuration");
        } else if (g.first == "category") {
          S s = g.second.is_string() ? g.second.text() : S();
          bool ok = !s.empty() && s.size() <= 256;
          for (char ch : s)
            if (static_cast<unsigned char>(ch) < 0x20) ok = false;
          if (ok) mac.set("category", str(s));
          else project(a, file, at("category"), "bundle." + key + ".category", "manual",
                       "Expected one line of at most 256 characters; not copied.", "configuration");
        } else if (g.first == "dmg") {
          project(a, file, at("dmg"), "bundle." + key + ".dmg", "manual",
                  "DMG layout needs an image: use `tureen build --format dmg`; the window size, background and contents are not copied.",
                  "configuration");
        } else if (oneof(g.first, {"entitlements", "signingIdentity", "providerShortName", "hardenedRuntime"})) {
          project(a, file, at(g.first), "bundle." + key + "." + g.first, "manual",
                  "macOS signing and entitlements are command-line flags of `tureen build` (--codesign, --notarize); the Tauri setting is not copied.",
                  "configuration");
        } else {
          project(a, file, at(g.first), "bundle." + key + "." + g.first, "manual",
                  "No Tureen equivalent; review it before packaging.", "configuration");
        }
      }
      if (!mac.fields().empty()) out = replace_field(std::move(out), "macos", mac);
    } else if (key == "targets") {
      project(a, file, at("targets"), "bundle.targets", "partial",
              "Tureen build formats are app (default) and, on macOS, dmg; choose one with --format. The Tauri target and installer settings are not copied.",
              "configuration");
    } else if (key == "active") {
      if (v.is_bool() && !v.as_bool())
        project(a, file, at("active"), "bundle.active", "n.a.", "Tureen build always stages the bundle; active: false is ignored.", "configuration");
    } else if (key == "createUpdaterArtifacts") {
      project(a, file, at("createUpdaterArtifacts"), "bundle.createUpdaterArtifacts", "manual",
              "Run `tureen publish` after `tureen build`; Tauri updater artifact generation is not copied.", "configuration");
    } else if (key == "fileAssociations") {
      project(a, file, at("fileAssociations"), "bundle.fileAssociations", "not-implemented",
              "Tureen does not register file associations; open files through a dialog or drag and drop.", "configuration");
    } else if (oneof(key, {"publisher", "homepage", "shortDescription", "longDescription", "license", "licenseFile", "category"})) {
      project(a, file, at(key), "bundle." + key, "manual",
              "No Tureen manifest field; keep it in the app or the distribution notes.", "configuration");
    } else if (oneof(key, {"linux", "windows", "iOS", "android"})) {
      project(a, file, at(key), "bundle." + key, "manual",
              "Platform-specific bundle settings are not copied; review them for that target.", "configuration");
    } else {
      project(a, file, at(key), "bundle." + key, "manual", "Unknown bundle key; not copied.", "configuration");
    }
  }
  if (!out.fields().empty()) manifest.set("bundle", out);
}

constexpr std::array kVite = {"vite.config.ts","vite.config.mts","vite.config.js","vite.config.mjs"};
S vite_config(const Project &pr) {
  for (auto *f:kVite) if (pr.has(f)) return f;
  return {};
}

// Tauri window options that Tureen windows do not have.
bool known_window_option(const S &k) {
  return oneof(k,{"decorations","transparent","resizable","fullscreen","alwaysOnTop","alwaysOnBottom","maxWidth",
                  "maxHeight","x","y","visible","skipTaskbar","maximized","minimizable",
                  "maximizable","closable","focus","focused","shadow",
                  "dragDropEnabled","contentProtected","visibleOnAllWorkspaces","windowEffects","incognito",
                  "additionalBrowserArgs","userAgent","tabbingIdentifier",
                  "zoomHotkeysEnabled","browserExtensionsEnabled","useHttpsScheme","devtools","parent","acceptFirstMouse",
                  "create","windowClassname","proxyUrl","scrollBarStyle","allowLinkPreview"});
}

// True when the app uses tauri-plugin-window-state: the Cargo.toml
// dependency, plugins.window-state in tauri.conf.json or a window-state
// capability. Migration then sets "state": true on every window so the
// runtime restores native geometry.
bool window_state_plugin(Project &pr, const Config &c) {
  fs::path cargo = c.base/"Cargo.toml";
  auto cargo_has_plugin = [&] {
    try {
      return pr.read(cargo).find("tauri-plugin-window-state") != S::npos;
    } catch (const std::runtime_error &) {
      return false;
    }
  };
  if (pr.has(cargo) && cargo_has_plugin()) return true;
  if (field(c.cfg,"plugins").get("window-state")) return true;
  auto from_cap = [](const V &cap) {
    for (const auto &p : field(cap,"permissions").items()) {
      S id = p.is_string() ? p.text() : val(p,"identifier");
      if (starts(id,"window-state:")) return true;
    }
    return false;
  };
  for (const auto &f : pr.files) {
    if (f.parent_path() != c.base/"capabilities" || f.extension() != ".json") continue;
    try {
      if (from_cap(pr.object(f))) return true;
    } catch (const std::runtime_error &) {
      continue;
    }
  }
  for (const auto &x : field(field(field(c.cfg,"app"),"security"),"capabilities").items())
    if (x.is_object() && from_cap(x)) return true;
  return false;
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
  tauri_bundle(pr,a,c,text,manifest);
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
    project(a,file,at("assetProtocol"),"app.security.assetProtocol","partial",
            "The local-file asset protocol is built in: assetUrl and convertFileSrc serve tureen://app/__tureen/file with Range and an "
            "fs:read check. The Tauri scope object is not copied; grant fs:read instead.","local-files-and-convertfilesrc");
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
  bool window_state=window_state_plugin(pr,c);
  if (ap.get("windows") && !field(ap,"windows").is_array()) throw std::runtime_error("app.windows: expected array");
  size_t index=0;
  for (auto &w:field(ap,"windows").items()) {
    if (!w.is_object()) throw std::runtime_error("app.windows: expected window objects");
    bool first=index++==0;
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
        if (first) {
          // Tauri apps often show their first window from Rust setup code,
          // which is not ported: keep it visible so that the app appears.
          project(a,file,wl,"window.visible","partial","The first window opens visible. If the page shows it itself, "
                  "set \"visible\": false in tureen.json and grant window:modify with label "+label+".","hidden-windows");
          continue;
        }
        win.set("visible",V::boolean(false));
        project(a,file,wl,"window.visible","mapped","Opens hidden at start; show() and hide() call window.show and "
                "window.hide, which need window:modify with label "+label+" in the window scope of the caller.",
                "hidden-windows");
      } else if (oneof(kv.first,{"minWidth","minHeight"})) {
        auto x=kv.second.is_number()?kv.second.as_int():std::nullopt;
        if (x && *x>=0 && *x<=16384) win.set(kv.first,kv.second);
        else project(a,file,wl,"window."+kv.first,"manual","Minimum size outside 0-16384 or not an integer; not copied.");
      } else if (kv.first=="center" && kv.second.is_bool()) {
        win.set("center",kv.second);
      } else if (kv.first=="preventOverflow" && kv.second.is_bool()) {
        win.set("preventOverflow",kv.second);
      } else if (kv.first=="hiddenTitle" && kv.second.is_bool()) {
        win.set("hiddenTitle",kv.second);
      } else if (kv.first=="backgroundColor") {
        S color=kv.second.is_string()?kv.second.text():S();
        if (ops::check_format("color",color)) win.set("backgroundColor",str(color));
        else project(a,file,wl,"window.backgroundColor","manual","Expected #RRGGBB or #RRGGBBAA; not copied.");
      } else if (kv.first=="titleBarStyle") {
        S style=kv.second.is_string()?kv.second.text():S();
        std::transform(style.begin(),style.end(),style.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
        if (oneof(style,{"visible","hidden","overlay"})) win.set("titleBarStyle",str(style));
        else if (style=="transparent") {
          win.set("titleBarStyle",str("hidden"));
          project(a,file,wl,"window.titleBarStyle: transparent","partial",
                  "Tauri's transparent style maps to hidden: content under a transparent title bar. Overlay adds "
                  "hiddenTitle semantics; overlay is copied as is.","window-chrome");
        } else project(a,file,wl,"window.titleBarStyle","manual","Expected visible, hidden, overlay or transparent; not copied.");
      } else if (kv.first=="theme") {
        S theme=kv.second.is_string()?kv.second.text():S();
        std::transform(theme.begin(),theme.end(),theme.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
        if (oneof(theme,{"light","dark"})) win.set("theme",str(theme));
        else project(a,file,wl,"window.theme","manual","Expected light or dark; system is the default.");
      } else if (kv.first=="trafficLightPosition") {
        auto x=field(kv.second,"x").is_number()?field(kv.second,"x").as_int():std::nullopt;
        auto y=field(kv.second,"y").is_number()?field(kv.second,"y").as_int():std::nullopt;
        bool shape=kv.second.is_object();
        for (auto &f:kv.second.fields()) if (f.first!="x" && f.first!="y") shape=false;
        // value_or keeps GCC from flagging the optional payload as maybe-uninitialized.
        auto xv=x.value_or(-1), yv=y.value_or(-1);
        if (shape && xv>=0 && xv<=1024 && yv>=0 && yv<=1024)
          win.set("trafficLightPosition",record({{"x",num(static_cast<size_t>(xv))},
                                                 {"y",num(static_cast<size_t>(yv))}}));
        else project(a,file,wl,"window.trafficLightPosition","manual",
                     "Expected an object with integer x and y from 0 to 1024; not copied.");
      } else if (kv.first!="label") {
        if (known_window_option(kv.first))
          project(a,file,wl,"window."+kv.first,"not-implemented",
                  "No equivalent option in tureen.json windows[].","not-implemented");
        else project(a,file,wl,"window."+kv.first,"manual","Unknown window option; not copied.");
      }
    }
    win.set("url",str(url));
    if (window_state) win.set("state",V::boolean(true));
    pr.p.windows.push(std::move(win));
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
    if (f.parent_path()==c.base && f!=c.conf && (!c.sidecar_found || f!=c.sidecar) &&
        starts(name,"tauri.") && f.extension()==".json")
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

// ---- Tauri sidecars ---------------------------------------------------------------------------

S command_name(const S &name) {
  S out;
  for (char c : name) {
    bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '.' || c == '_' || c == '-';
    if (ok) out += c;
    else if (!out.empty() && out.back() != '-') out += '-';
  }
  while (!out.empty() && out.back() == '-') out.pop_back();
  if (out.empty()) out = "sidecar";
  if (out.size() > 64) out.resize(64);
  return out;
}

// Adds a command to modules.process.commands. False when the name is taken.
bool add_process_command(V &manifest, const S &name, V command) {
  V modules = manifest.get("modules") ? *manifest.get("modules") : V::object();
  if (!modules.is_object()) modules = V::object();
  V process = modules.get("process") ? *modules.get("process") : V::object();
  if (!process.is_object()) process = V::object();
  V commands = process.get("commands") ? *process.get("commands") : V::object();
  if (!commands.is_object()) commands = V::object();
  if (commands.get(name)) return false;
  commands.set(name, std::move(command));
  process = replace_field(process, "commands", commands);
  modules = replace_field(modules, "process", process);
  manifest = replace_field(std::move(manifest), "modules", modules);
  return true;
}

// "binaries/ffmpeg-aarch64-apple-darwin" -> "ffmpeg"; a name without a
// target-triple suffix is itself.
S sidecar_base_name(const S &path) {
  S base = fs::path(path).filename().generic_string();
  for (size_t i = 0; i < base.size(); i++)
    if (base[i] == '-' && triple_suffix(base.substr(i + 1))) return base.substr(0, i);
  return base;
}

// Plain string literals after the first argument of every resolve_tool(...)
// call: resolve_tool("TUREEN_FFMPEG", "ffmpeg") adds "ffmpeg". Only a
// literal second argument is trusted; an expression is skipped.
std::vector<std::pair<S, size_t>> resolve_tool_names(const S &text) {
  std::vector<std::pair<S, size_t>> out;
  const S key = "resolve_tool";
  size_t at = 0;
  while ((at = text.find(key, at)) != S::npos) {
    const size_t call = at;
    at += key.size();
    if (call > 0) {
      char before = text[call - 1];
      if (std::isalnum(static_cast<unsigned char>(before)) || before == '_') continue;
    }
    size_t open = text.find_first_not_of(" \t\r\n", call + key.size());
    if (open == S::npos || text[open] != '(') continue;
    std::vector<std::pair<size_t, size_t>> args;
    size_t depth = 1, start = open + 1;
    bool closed = false;
    for (size_t i = open + 1; i < text.size(); i++) {
      char ch = text[i];
      if (ch == '"') {
        for (i++; i < text.size(); i++) {
          if (text[i] == '\\') i++;
          else if (text[i] == '"') break;
        }
        continue;
      }
      if (ch == '/' && i + 1 < text.size() && text[i + 1] == '/') {
        i = text.find('\n', i);
        if (i == S::npos) break;
        continue;
      }
      if (ch == '(' || ch == '[' || ch == '{') depth++;
      else if (ch == ')' || ch == ']' || ch == '}') {
        if (--depth == 0) {
          args.emplace_back(start, i);
          closed = true;
          break;
        }
      } else if (ch == ',' && depth == 1) {
        args.emplace_back(start, i);
        start = i + 1;
      }
    }
    if (!closed) continue;
    if (args.size() < 2) continue;  // resolve_tool("ENV", "name"): the name is not the first argument
    size_t line = 1 + static_cast<size_t>(
                            std::count(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(call), '\n'));
    size_t first = 1;
    for (size_t i = first; i < args.size(); i++) {
      S arg = text.substr(args[i].first, args[i].second - args[i].first);
      size_t a = arg.find_first_not_of(" \t\r\n");
      if (a == S::npos || arg[a] != '"') continue;
      S name;
      bool ok = true;
      for (size_t j = a + 1; j < arg.size(); j++) {
        if (arg[j] == '\\') {
          ok = false;
          break;
        }
        if (arg[j] == '"') {
          if (arg.find_first_not_of(" \t\r\n", j + 1) != S::npos) ok = false;
          break;
        }
        if (static_cast<unsigned char>(arg[j]) < 0x20) {
          ok = false;
          break;
        }
        name += arg[j];
      }
      if (!ok || name.empty() || name.size() > 64 || name.find_first_of("/\\ \t\r\n") != S::npos) continue;
      out.emplace_back(name, line);
    }
  }
  return out;
}

// Command::new_sidecar("name") becomes a bundle.externalBin entry (the file
// or its target-triple variants) and a process command skeleton. The args,
// env and cwd of the command cannot be inferred; the report asks for them.
//
// A bundled tool that is resolved by hand (bundle.externalBin plus
// resolve_tool("ENV", "name") in src-tauri/src/binaries.rs) gets a command
// too, because the frontend Command.sidecar call rejects in Tureen.
void apply_sidecars(Project &pr, Analysis &a, const Config &c, V &manifest, const migration::RustScan &scan) {
  const S base = c.base.generic_string();
  std::set<S> done;
  for (const auto &r : scan.refs) {
    if (r.kind != "native" || r.name != "Command::new_sidecar" || r.detail.empty()) continue;
    const S &name = r.detail;
    if (!done.insert(name).second) continue;
    V bundle = manifest.get("bundle") ? *manifest.get("bundle") : V::object();
    if (!bundle.is_object()) bundle = V::object();
    V bins = bundle.get("externalBin") && bundle.get("externalBin")->is_array() ? *bundle.get("externalBin") : V::array();
    std::set<S> have;
    for (const auto &x : bins.items()) have.insert(x.text());
    std::vector<S> files;
    for (const auto &x : bins.items()) {
      S b = fs::path(x.text()).filename().generic_string();
      if (b == name || (starts(b, name + "-") && triple_suffix(b.substr(name.size() + 1)))) files.push_back(x.text());
    }
    if (files.empty()) {
      for (const auto &f : pr.files) {
        if (!under(f, base)) continue;
        S b = f.filename().generic_string();
        if (b == name || (starts(b, name + "-") && triple_suffix(b.substr(name.size() + 1))))
          files.push_back(f.generic_string());
      }
      std::sort(files.begin(), files.end());
      for (const auto &f : files)
        if (have.insert(f).second) bins.push(str(f));
    }
    if (files.empty()) {
      project(a, r.file, r.line, "sidecar " + name, "manual",
              "No file named \"" + name + "\" or \"" + name + "-<target-triple>\" was found in bundle.externalBin or the project: "
              "add it to bundle.externalBin, then declare the command in modules.process.commands.",
              "configuration");
      continue;
    }
    if (files.size() > 15) files.resize(15);
    S cmdname = command_name(name);
    V modules = manifest.get("modules") ? *manifest.get("modules") : V::object();
    if (!modules.is_object()) modules = V::object();
    V process = modules.get("process") ? *modules.get("process") : V::object();
    if (!process.is_object()) process = V::object();
    V commands = process.get("commands") ? *process.get("commands") : V::object();
    if (!commands.is_object()) commands = V::object();
    if (commands.get(cmdname)) {
      project(a, r.file, r.line, "sidecar " + name, "manual",
              "A process command named \"" + cmdname + "\" already exists; declare the sidecar by hand.", "configuration");
      continue;
    }
    V programs = V::array();
    std::vector<S> basenames;
    for (const auto &f : files) {
      S b = fs::path(f).filename().generic_string();
      basenames.push_back(b);
      programs.push(str("$EXEDIR/" + b));
    }
    if (name.find_first_of("/\\") == S::npos) programs.push(str(name));
    V cmd = V::object();
    cmd.set("program", programs);
    cmd.set("args", V::array());
    commands.set(cmdname, cmd);
    process = replace_field(process, "commands", commands);
    modules = replace_field(modules, "process", process);
    bundle = replace_field(bundle, "externalBin", bins);
    manifest = replace_field(std::move(manifest), "modules", modules);
    manifest = replace_field(std::move(manifest), "bundle", bundle);
    project(a, r.file, r.line, "sidecar " + name, "partial",
            "Added process command \"" + cmdname + "\" with $EXEDIR candidates " + join_names(basenames) + " and \"" + name +
                "\" as the PATH fallback. Review args, env and cwd; the frontend Command.sidecar call must use the command name.",
            "configuration", "process");
  }

  // External tools that the app resolves itself: every bundle.externalBin
  // basename (without its target-triple suffix) and every literal
  // resolve_tool("ENV", "name") in src-tauri/src/binaries.rs. The frontend
  // Command.sidecar call rejects, so the app needs a declared command.
  V bundle = manifest.get("bundle") ? *manifest.get("bundle") : V::object();
  if (!bundle.is_object()) bundle = V::object();
  V bins = bundle.get("externalBin") && bundle.get("externalBin")->is_array() ? *bundle.get("externalBin") : V::array();
  std::map<S, std::vector<S>> entries;
  std::set<S> names;
  for (const auto &x : bins.items()) {
    S name = sidecar_base_name(x.text());
    if (name.empty() || name.find_first_of("/\\") != S::npos) continue;
    entries[name].push_back(x.text());
    names.insert(name);
  }
  fs::path rs = c.base/"src/binaries.rs";
  std::map<S, size_t> tool_line;
  if (pr.has(rs)) {
    try {
      for (const auto &t : resolve_tool_names(pr.read(rs))) {
        names.insert(t.first);
        tool_line[t.first] = t.second;
      }
    } catch (const std::runtime_error &e) {
      project(a, rs.generic_string(), 0, "resolve_tool", "manual",
              S("Not scanned (") + e.what() + "): list its tools in modules.process.commands.", "configuration");
    }
  }
  const S config_file = (c.sidecar_found ? c.sidecar : c.conf).generic_string();
  for (const auto &name : names) {
    if (!done.insert(name).second) continue;  // Command::new_sidecar already declared it
    std::vector<S> listed = entries.count(name) ? entries[name] : std::vector<S>();
    std::vector<S> files, missing;
    for (const auto &f : listed) {
      std::error_code ec;
      auto st = fs::symlink_status(pr.root/f, ec);
      if (!ec && fs::is_regular_file(st)) files.push_back(f);
      else missing.push_back(f);
    }
    S cmdname = command_name(name);
    if (!listed.empty() && files.empty()) {
      project(a, config_file, 0, "process command " + cmdname, "manual",
              "bundle.externalBin lists " + join_names(listed) +
                  ", but the file is missing or not a regular file. No process command was added: create the file, or stage the "
                  "selected target variant as the base name.",
              "configuration");
      continue;
    }
    std::vector<S> programs, staged;
    auto add = [&](const S &p) {
      if (programs.size() < 16 && std::find(programs.begin(), programs.end(), p) == programs.end()) programs.push_back(p);
    };
    for (const auto &f : files) {
      S b = fs::path(f).filename().generic_string();
      staged.push_back(b);
      if (programs.size() < 8) add("$EXEDIR/" + b);
    }
    add("$EXEDIR/" + name);
    add("$EXEDIR/binaries/" + name);
    add("$RESOURCE/" + name);
    add("$RESOURCE/binaries/" + name);
    add("/opt/homebrew/bin/" + name);
    add("/usr/local/bin/" + name);
    add("/usr/bin/" + name);
    add(name);
    V program = V::array();
    for (const auto &p : programs) program.push(str(p));
    V cmd = V::object();
    cmd.set("program", program);
    cmd.set("args", V::array());
    cmd.set("allowOverride", V::boolean(true));
    if (!add_process_command(manifest, cmdname, std::move(cmd))) {
      project(a, config_file, 0, "process command " + cmdname, "manual",
              "A process command named \"" + cmdname + "\" already exists; declare the external tool \"" + name +
                  "\" by hand.",
              "configuration");
      continue;
    }
    S note = "Added process command \"" + cmdname + "\" for the external tool \"" + name + "\"";
    if (!staged.empty()) note += " with the staged basenames " + join_names(staged, 8);
    if (!missing.empty()) note += "; missing externalBin files were skipped (" + join_names(missing) + ")";
    note += ". Tureen stages externalBin by basename: use these exact candidates or stage the selected target variant as the base "
            "name. The command sets allowOverride, so the app can call process.setProgramOverride after a user pick. Review args, "
            "env and cwd, and whether the app exposes a binary override.";
    if (staged.size() > 8) note += " Only the first 8 staged variants are listed; a command accepts 16 candidates.";
    S rfile = config_file;
    size_t rline = 0;
    if (listed.empty() && tool_line.count(name)) {
      rfile = rs.generic_string();
      rline = tool_line[name];
    }
    project(a, rfile, rline, "process command " + cmdname, "partial", note, "configuration", "process");
  }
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

Mapping native_ref(const S &name, const S &detail = {}) {
  if (name == "manage") return {"manual", "", "Keep state in an object owned by the host and captured by handlers, or in TS module state."};
  if (name == "setup") return {"manual", "", "Startup code: run it in a custom host before rt.run(), or from the page on load."};
  if (name == "on_window_event" || name == "on_page_load")
    return {"manual", "", "Use rt.on_window_closed or rt.on_last_window_closed in a custom host; other window events are not implemented."};
  if (name == "on_menu_event") return {"partial", "menu", "Menu clicks arrive as the menu.click event; the menu shim dispatches them to item actions."};
  if (name == "on_tray_icon_event") return {"partial", "tray", "Tray activations arrive as tray.click and tray.menu events; TrayIcon.new in the shim takes action."};
  if (name.find("uri_scheme_protocol") != S::npos) {
    size_t eol = detail.find('\n');
    bool local = eol != S::npos && detail.compare(0, eol, "local") == 0;
    S scheme = eol == S::npos ? S() : detail.substr(eol + 1);
    if (scheme.empty())
      return {"manual", "", "The URI scheme name is not a literal: use assetUrl(path) for local files, or keep the scheme in a custom host."};
    if (local)
      return {"partial", "tureen://app/__tureen/file",
              "Serves local files: replace it with assetUrl(path) (or convertFileSrc) in the page; the runtime file route serves GET and HEAD "
              "with Range and an fs:read check. The Tauri scheme \"" + scheme + "\" is not registered: review the URL shape, headers and MIME."};
    return {"manual", "", "Custom URI scheme \"" + scheme + "\" does not serve local files: keep it in a custom host, or serve its files with "
            "assetUrl(path)."};
  }
  if (name == "invoke_system") return {"not-implemented", "", "The IPC transport is fixed."};
  if (name == "Command::new") return {"partial", "process", "Declare the program in modules.process.commands and call process.run or process.spawn."};
  if (name == "Command::new_sidecar") {
    if (detail.empty())
      return {"manual", "", "Sidecar name is not a literal: list its file in bundle.externalBin and declare a modules.process.commands command "
              "with a program candidate list."};
    return {"partial", "bundle.externalBin, process", "Sidecar \"" + detail + "\" maps to a bundle.externalBin entry and a "
            "modules.process.commands skeleton; review its args, env and cwd, then call process.run or process.spawn with the command name. "
            "The frontend Command.sidecar call still rejects: use Command.create(\"<command>\")."};
  }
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
      add(a,a.native,r.file,r.line,r.name,{{"name", str(r.name)}},native_ref(r.name,r.detail));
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
  Config c=load_config(pr,a);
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
  static const std::initializer_list<std::pair<const char *, const char *>> titles = {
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

S config_ts(const V &windows) {
  S out="// Written by `tureen migrate` from tauri.conf.json: the windows of the app,\n"
        "// so that shims can tell which window a page is in before window.getInfo answers.\n"
        "export const windows: { label: string; url?: string }[] = [\n";
  for (auto &w:windows.items())
    out+="  { label: "+json::write(field(w,"label"))+", url: "+json::write(field(w,"url"))+" },\n";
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
    Config c=load_config(pr,a);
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
    apply_sidecars(pr,a,c,manifest,b.rust);
    shims=migration::shim_files();
    shims["config.ts"]=config_ts(pr.p.windows);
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
                     shims["config.ts"]=config_ts(pr.p.windows); }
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
  const S from = args ? args->get("--from").value_or("") : "";
  if (!args || args->positional.size()!=1 || !oneof(from,{"tauri","electron"}))
    return report({"E_USAGE",error.empty()?usage:error,usage,kUsage},machine);
  bool port=args->has("--report")||args->has("--stubs");
  S module=args->get("--module").value_or("");
  if ((port || args->has("--check")) && from!="tauri")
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
    return migrate(pr,from,args->has("--write"),args->has("--json"),args->has("--stubs"),module);
  } catch (const std::exception &e) {
    return report({"E_MIGRATE",e.what(),"Review the project and the migration guide.",kConfig},args->has("--json"));
  }
}
}  // namespace tureen::cli
