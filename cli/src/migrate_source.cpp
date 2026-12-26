#include "migrate.h"

#include <algorithm>
#include <cctype>
#include <initializer_list>
#include <set>
#include <stdexcept>
#include <string_view>

namespace tureen::cli::migration {
void Plan::note(const std::string &file, size_t line, std::string item, std::string action, bool mapped) {
  flag(file, line, std::move(item), std::move(action), mapped ? "mapped" : "manual", {});
}
void Plan::flag(const std::string &file, size_t line, std::string item, std::string action, const std::string &status,
                const std::string &docs) {
  finding_bytes += file.size() + item.size() + action.size() + docs.size();
  if (findings.items().size() >= 16000 || finding_bytes > (8u << 20))
    throw std::runtime_error("migration report exceeds size or finding limit");
  V row = V::object();
  row.set("file", V::string(file));
  row.set("line", V::number(static_cast<int64_t>(line)));
  row.set("item", V::string(std::move(item)));
  row.set("action", V::string(std::move(action)));
  row.set("status", V::string(status));
  if (!docs.empty()) row.set("docs", V::string(docs));
  findings.push(std::move(row));
}
namespace {
struct Token {
  std::string_view s;
  size_t pos, line;
  bool quoted() const { return s.size() >= 2 && (s.front() == '"' || s.front() == '\'') && s.back() == s.front(); }
  std::string value() const { return std::string(quoted() ? s.substr(1, s.size()-2) : s); }
};
bool word(unsigned char c) { return std::isalnum(c) || c == '_' || c == '$' || c >= 128; }
bool word(std::string_view s) { return !s.empty() && word(static_cast<unsigned char>(s.front())); }
std::vector<Token> lex(std::string_view s) {
  std::vector<Token> out;
  size_t line = 1;
  for (size_t i = 0; i < s.size();) {
    size_t start = i, ln = line;
    char c = s[i++];
    if (std::isspace(static_cast<unsigned char>(c))) { line += c == '\n'; continue; }
    if (s.substr(start,2) == "//") {
      i = s.find('\n',i);
      if (i == s.npos) i = s.size();
      continue;
    }
    if (s.substr(start,2) == "/*") {
      i = s.find("*/",i+1);
      i = i == s.npos ? s.size() : i+2;
      auto comment = s.substr(start, i - start);
      line += std::count(comment.begin(), comment.end(), '\n');
      continue;
    }
    if (c == '"' || c == '\'' || c == '`') {
      while (i < s.size()) {
        char ch = s[i++];
        if (ch == c) break;
        if (ch == '\\' && i < s.size()) i++;
      }
      auto literal = s.substr(start, i - start);
      line += std::count(literal.begin(), literal.end(), '\n');
    } else if (word(c)) {
      while (i < s.size() && word(s[i])) i++;
    }
    if (out.size() >= 200000) throw std::runtime_error("source token limit exceeded");
    out.push_back({s.substr(start,i-start),start,ln});
  }
  for (int k=0;k<12;k++) out.push_back({{},s.size(),line});
  return out;
}

// Skip complete static import declarations in the preamble even when their
// bindings are not candidates (React, CSS, namespace or mixed imports).
size_t next_import(const std::vector<Token> &t, size_t i, size_t n) {
  size_t j = i+1;
  if (!t[j].quoted()) {
    for (; j<n && j-i<256 && t[j].s!="from"; j++) {
      auto s=t[j].s;
      if (!word(s.front()) && s!="*" && s!="," && s!="{" && s!="}") return i;
    }
    if (t[j].s!="from") return i;
    ++j;
    if (!t[j].quoted()) return i;
  }
  return t[j+1].s==";" ? j+2 : i;
}

// Imports that become local functions over the SDK. The function keeps the
// Tauri name and call shape; `ts` adds parameter types for TypeScript.
struct Shim {
  const char *module, *name, *ns, *alias, *permission, *js, *ts;
};
constexpr const char *kEvent = "@tauri-apps/api/event", *kPath = "@tauri-apps/api/path", *kApp = "@tauri-apps/api/app";
constexpr const char *kDialogOptions =
    "const o: { title?: string; kind?: \"info\" | \"warning\" | \"error\" } = typeof options === \"string\" ? "
    "{ title: options } : options ?? {};";
const std::initializer_list<Shim> kShims = {
  {"@tauri-apps/plugin-clipboard-manager","readText","clipboard","tureenClipboard","clipboard:read",
   "function readText() { return tureenClipboard.readText(); }",nullptr},
  {"@tauri-apps/plugin-clipboard-manager","writeText","clipboard","tureenClipboard","clipboard:write",
   "function writeText(text) { return tureenClipboard.writeText({ text }); }",
   "function writeText(text: string) { return tureenClipboard.writeText({ text }); }"},
  {"@tauri-apps/plugin-opener","openUrl","shell","tureenShell","shell:open",
   "function openUrl(url) { return tureenShell.open({ url: String(url) }); }",
   "function openUrl(url: string | URL) { return tureenShell.open({ url: String(url) }); }"},
  {kEvent,"listen","listen","tureenListen","none",
   "async function listen(event, handler) { return tureenListen(event, (payload) => handler({ event, id: 0, payload })); }",
   "async function listen<T>(event: string, handler: (e: { event: string; id: number; payload: T }) => void) "
   "{ return tureenListen<T>(event, (payload) => handler({ event, id: 0, payload })); }"},
  {kEvent,"emit","event","tureenEvent","event:emit",
   "function emit(event, payload) { return tureenEvent.emit({ name: event, payload }); }",
   "function emit(event: string, payload?: unknown) { return tureenEvent.emit({ name: event, payload }); }"},
  {kPath,"appDataDir","path","tureenPath","path:read","function appDataDir() { return tureenPath.appDataDir(); }",nullptr},
  {kPath,"appConfigDir","path","tureenPath","path:read","function appConfigDir() { return tureenPath.appConfigDir(); }",nullptr},
  {kPath,"appCacheDir","path","tureenPath","path:read","function appCacheDir() { return tureenPath.appCacheDir(); }",nullptr},
  {kPath,"appLogDir","path","tureenPath","path:read","function appLogDir() { return tureenPath.appLogDir(); }",nullptr},
  {kPath,"homeDir","path","tureenPath","path:read","function homeDir() { return tureenPath.homeDir(); }",nullptr},
  {kPath,"tempDir","path","tureenPath","path:read","function tempDir() { return tureenPath.tempDir(); }",nullptr},
  {kPath,"resourceDir","path","tureenPath","path:read","function resourceDir() { return tureenPath.resourceDir(); }",nullptr},
  {kPath,"documentDir","path","tureenPath","path:read","function documentDir() { return tureenPath.documentDir(); }",nullptr},
  {kPath,"downloadDir","path","tureenPath","path:read","function downloadDir() { return tureenPath.downloadDir(); }",nullptr},
  {kApp,"getName","app","tureenApp","app:read","async function getName() { return (await tureenApp.getInfo()).name; }",nullptr},
  {kApp,"getVersion","app","tureenApp","app:read",
   "async function getVersion() { return (await tureenApp.getInfo()).version; }",nullptr},
  {"@tauri-apps/plugin-process","exit","app","tureenApp","app:exit",
   "function exit(code) { return tureenApp.exit({ code: code ?? 0 }); }",
   "function exit(code?: number) { return tureenApp.exit({ code: code ?? 0 }); }"},
  {"@tauri-apps/plugin-dialog","message","dialog","tureenDialog","dialog:message",
   "function message(message, options) { const o = typeof options === \"string\" ? { title: options } : options ?? {}; "
   "return tureenDialog.message({ message, title: o.title, kind: o.kind }); }",
   "function message(message: string, options?: string | { title?: string; kind?: \"info\" | \"warning\" | \"error\" }) { "
   "@O return tureenDialog.message({ message, title: o.title, kind: o.kind }); }"},
  {"@tauri-apps/plugin-dialog","ask","dialog","tureenDialog","dialog:message",
   "function ask(message, options) { const o = typeof options === \"string\" ? { title: options } : options ?? {}; "
   "return tureenDialog.confirm({ message, title: o.title, kind: o.kind }); }",
   "function ask(message: string, options?: string | { title?: string; kind?: \"info\" | \"warning\" | \"error\" }) { "
   "@O return tureenDialog.confirm({ message, title: o.title, kind: o.kind }); }"},
  {"@tauri-apps/plugin-dialog","confirm","dialog","tureenDialog","dialog:message",
   "function confirm(message, options) { const o = typeof options === \"string\" ? { title: options } : options ?? {}; "
   "return tureenDialog.confirm({ message, title: o.title, kind: o.kind }); }",
   "function confirm(message: string, options?: string | { title?: string; kind?: \"info\" | \"warning\" | \"error\" }) { "
   "@O return tureenDialog.confirm({ message, title: o.title, kind: o.kind }); }"},
  {"@tauri-apps/plugin-notification","sendNotification","notification","tureenNotification","notification:show",
   "function sendNotification(options) { const o = typeof options === \"string\" ? { title: options } : options; "
   "void tureenNotification.show({ title: o.title, body: o.body }); }",
   "function sendNotification(options: string | { title: string; body?: string }) { "
   "const o: { title: string; body?: string } = typeof options === \"string\" ? { title: options } : options; "
   "void tureenNotification.show({ title: o.title, body: o.body }); }"},
  {"@tauri-apps/plugin-log","trace","log","tureenLog","log:write",
   "function trace(message) { return tureenLog.write({ level: \"trace\", message }); }",
   "function trace(message: string) { return tureenLog.write({ level: \"trace\", message }); }"},
  {"@tauri-apps/plugin-log","debug","log","tureenLog","log:write",
   "function debug(message) { return tureenLog.write({ level: \"debug\", message }); }",
   "function debug(message: string) { return tureenLog.write({ level: \"debug\", message }); }"},
  {"@tauri-apps/plugin-log","info","log","tureenLog","log:write",
   "function info(message) { return tureenLog.write({ level: \"info\", message }); }",
   "function info(message: string) { return tureenLog.write({ level: \"info\", message }); }"},
  {"@tauri-apps/plugin-log","warn","log","tureenLog","log:write",
   "function warn(message) { return tureenLog.write({ level: \"warn\", message }); }",
   "function warn(message: string) { return tureenLog.write({ level: \"warn\", message }); }"},
  {"@tauri-apps/plugin-log","error","log","tureenLog","log:write",
   "function error(message) { return tureenLog.write({ level: \"error\", message }); }",
   "function error(message: string) { return tureenLog.write({ level: \"error\", message }); }"},
};
const Shim *find_shim(std::string_view module, std::string_view name) {
  for (const auto &s : kShims)
    if (module == s.module && name == s.name) return &s;
  return nullptr;
}
std::string shim_text(const Shim &s, bool typed) {
  std::string out = typed && s.ts ? s.ts : s.js;
  auto at = out.find("@O");
  if (at != out.npos) out.replace(at, 2, kDialogOptions);
  return out;
}
bool ends_with(const std::string &s, std::string_view suffix) {
  return s.size() >= suffix.size() && s.compare(s.size()-suffix.size(), suffix.size(), suffix) == 0;
}
}  // namespace

std::string source(Plan &p, const std::string &file, const std::string &input, bool tauri, bool main) {
  auto t = lex(input);
  size_t n = t.size()-12, prefix = 0, copied = 0;
  // JS line comments can end at CR, LS or PS. The inventory lexer counts LF;
  // do not use its offsets for a rewrite if those boundaries could disagree.
  if (input.find("\xe2\x80\xa8") != input.npos || input.find("\xe2\x80\xa9") != input.npos)
    prefix = n;
  for (size_t pos = input.find('\r'); pos != input.npos; pos = input.find('\r',pos+1))
    if (pos+1 == input.size() || input[pos+1] != '\n') prefix = n;
  std::string changed;
  std::set<std::string> invokes{"invoke"}, imported;
  // Ambient modules can contain import declarations, but not function bodies.
  for (auto suffix : {".d.ts",".d.mts",".d.cts"})
    if (ends_with(file,suffix)) prefix=n;
  bool typed = false;
  for (auto suffix : {".ts",".tsx",".mts",".cts"}) typed = typed || ends_with(file,suffix);
  bool escapes = input.find('\\') != input.npos;
  // Renaming invoke literals outside the preamble needs a token stream that
  // matches the JS grammar: a `/` may start a regular expression or a JSX
  // closing tag, and `${` nests code in a template. Either can hide quotes.
  bool calls = tauri && prefix == 0 && !p.ops.empty() && input.find("@tauri-apps/api/core") != input.npos;
  for (size_t i = 0; calls && i < n; i++)
    if (t[i].s == "/" || (t[i].s.front() == '`' && t[i].s.find("${") != std::string_view::npos)) calls = false;
  for (size_t i = 0; i < n; i++) {
    auto at = [&](size_t k) { return t[i+k].s; };
    auto note = [&](std::string item, std::string action, bool mapped = false) {
      p.note(file,t[i].line,std::move(item),std::move(action),mapped);
    };
    if (tauri && at(0) == "invoke" && at(1) == "as") invokes.insert(t[i+2].value());
    if (tauri && invokes.count(t[i].value()) && !t[i].quoted() && (at(1) == "(" || at(1) == "<")) {
      size_t j = i+1;
      if (at(1) == "<") while (j < n && j-i < 64 && t[j].s != "(") j++;
      bool literal = t[j].s == "(" && t[j+1].quoted() && (t[j+2].s=="," || t[j+2].s==")");
      auto op = literal ? p.ops.find(t[j+1].value()) : p.ops.end();
      if (calls && op != p.ops.end() && t[j+1].s.find('\\') == std::string_view::npos && t[j+1].pos >= copied) {
        changed.append(input,copied,t[j+1].pos-copied);
        changed += t[j+1].s.front() + op->second + t[j+1].s.front();
        copied = t[j+1].pos + t[j+1].s.size();
        note("invoke " + op->first,"Renamed to operation " + op->second + "; port its handler from tureen-port.",true);
      } else {
        note("invoke " + (literal ? t[j+1].value() : "(dynamic)"),
             op != p.ops.end() ? "Rename to operation " + op->second + " and port its handler."
                               : "Port the command handler and verify its arguments and result.");
      }
    }
    // Only rewrite a prefix of unambiguous, complete static import declarations.
    bool preamble = tauri && i == prefix && at(0) == "import";
    if (preamble) prefix = next_import(t,i,n);
    std::vector<size_t> names;
    size_t j = i+2;
    if (preamble && at(1) == "{") {
      while (j < n && j-i < 64 && word(t[j].s)) {
        names.push_back(j++);
        if (t[j].s != ",") break;
        j++;
      }
    }
    if (!names.empty() && t[j].s == "}" && t[j+1].s == "from" && t[j+2].quoted() && t[j+3].s == ";") {
      std::string mod = t[j+2].value(), replacement, imports, functions;
      const Token &modTok = t[j+2];
      size_t begin = modTok.pos, end = begin+modTok.s.size();
      if (mod == "@tauri-apps/api/core" && names.size() == 1 && t[names[0]].s == "invoke") replacement = "\"@tureen/api\"";
      std::vector<const Shim *> found;
      for (size_t k : names) found.push_back(find_shim(mod,t[k].s));
      size_t first = t[names.front()].pos, last = t[names.back()].pos + t[names.back()].s.size();
      bool ok = replacement.empty() && !escapes && input.substr(first,last-first).find('/') == std::string::npos;
      std::set<std::string> aliases;
      for (const Shim *s : found) {
        ok = ok && s && (imported.count(s->alias) || input.find(s->alias) == input.npos);
        if (!ok) break;
        if (!imported.count(s->alias) && aliases.insert(s->alias).second)
          imports += std::string(imports.empty() ? "" : ", ") + s->ns + " as " + s->alias;
        functions += "\n" + shim_text(*s,typed);
      }
      if (ok) {
        imported.insert(aliases.begin(),aliases.end());
        // Preserve comments, local binding and function hoisting.
        begin = first; end = t[j+3].pos+1;
        replacement = imports + input.substr(last,modTok.pos-last) + "\"@tureen/api\"" +
                      input.substr(modTok.pos+modTok.s.size(),end-modTok.pos-modTok.s.size()) + functions;
      }
      if (!replacement.empty()) {
        changed.append(input,copied,begin-copied); changed += replacement; copied = end;
        for (size_t k = 0; k < names.size(); k++)
          note(mod + " " + std::string(t[names[k]].s),
               ok ? std::string("Local function over @tureen/api; grant ") + found[k]->permission + "."
                  : "Import from @tureen/api; review permissions.",true);
        i = j+3;
      }
    } else if (tauri && t[i].quoted() && t[i].s.substr(1,12) == "@tauri-apps/") {
      size_t start = i;
      while (start && i-start<100 && t[start].s!="import" && t[start].s!="export" &&
             t[start].s!="require" && t[start-1].s!=";") start--;
      bool declaration=t[start].s=="import" || t[start].s=="export" || t[start].s=="require";
      note(declaration ? input.substr(t[start].pos,t[i].pos+at(0).size()-t[start].pos) : t[i].value(),
           "Review imported bindings; no automatic signature conversion.");
    }
    if (tauri) {
      if (at(0)=="__TAURI__" && at(1)==".")
        note("__TAURI__."+t[i+2].value(),"Replace global Tauri access with an explicit SDK import.");
      continue;
    }
    if (t[i].quoted() && (at(0).substr(1,5) == "node:" ||
        (i>=2 && t[i-2].s=="require" && t[i-1].s=="(" && t[i].value()!="electron")))
      note(t[i].value(),"Review module dependency; Node libraries cannot run in the system WebView.");
    if ((at(0) == "ipcMain" || at(0) == "contextBridge" || at(0) == "ipcRenderer" || at(0) == "Menu" ||
         at(0) == "dialog" || at(0) == "shell") && at(1) == ".") {
      note(t[i].value()+"."+t[i+2].value()+" "+
               (t[i+4].quoted() && (at(5)=="," || at(5)==")") ? t[i+4].value() : "(dynamic)"),
           "Port the exposed API, channel or desktop operation explicitly.");
      if (at(0) == "contextBridge" && at(2) == "exposeInMainWorld" && at(6) == "{") {
        int depth = 0;
        for (size_t member=i+6; member<n && member-i<4096; member++) {
          auto s=t[member].s;
          if (depth==1 && (t[member-1].s=="{" || t[member-1].s==",") &&
              (t[member+1].s==":" || t[member+1].s=="("))
            p.note(file,t[member].line,t[i+4].value()+"."+t[member].value(),"Port preload API member and validate its inputs.");
          if (s=="{" || s=="(" || s=="[") depth++;
          if (s=="}" || s==")" || s=="]") depth--;
          if (!depth) break;
        }
      }
    }
    if (at(0) != "BrowserWindow" || at(1) != "(") continue;
    note("BrowserWindow",main ? "Review window lifecycle, preload and loaded URL." : "Outside the main entry; port manually.");
    bool constructed = (i && t[i-1].s=="new") || (i>=3 && t[i-1].s=="." && t[i-3].s=="new");
    if (!main || !constructed || at(2) != "{") continue;
    V w = V::object();
    w.set("label",V::string(p.windows.items().empty()?"main":"window-"+std::to_string(p.windows.items().size()+1)));
    j = i+3;
    while (j < n && t[j].s != "}") {
      std::string key = t[j].value();
      if (t[j+1].s != ":" || w.get(key)) break;
      size_t v = j+2, k = v;
      int depth = 0;
      for (; k < n; k++) {
        auto s = t[k].s;
        if (!depth && (s == "," || s == "}")) break;
        if (s == "(" || s == "[" || s == "{") depth++;
        if (s == ")" || s == "]" || s == "}") depth--;
        if (depth < 0) break;
      }
      if (k == n || (t[k].s != "," && t[k].s != "}")) break;
      bool mapped = false;
      if (k == v+1 && key == "title" && t[v].quoted() && t[v].s.find('\\') == t[v].s.npos && !t[v].value().empty()) {
        w.set(key,V::string(t[v].value())); mapped = true;
      } else if (k == v+1 && (key == "width" || key == "height")) {
        auto num = json::parse(t[v].s);
        auto x = num.value.as_int();
        if (x && *x >= 100 && *x <= 16384) { w.set(key,num.value); mapped = true; }
      }
      p.note(file,t[j].line,"BrowserWindow."+key,mapped?"Literal window option.":"Port this option manually.",mapped);
      j = k + (t[k].s == ",");
    }
    if (j < n && t[j].s == "}" && t[j+1].s == ")") p.windows.push(std::move(w));
    else note("BrowserWindow options","Dynamic or incomplete options; no window emitted.");
    i = j < n ? j : n;
  }
  changed.append(input,copied,std::string::npos);
  return changed;
}
}  // namespace tureen::cli::migration

namespace tureen::cli::migration {
void scan_js(const std::string &input, std::vector<JsImport> &imports, std::vector<JsCall> &calls) {
  auto t = lex(input);
  size_t n = t.size()-12;
  const std::set<std::string> events{"listen","once","emit","emitTo"};
  std::set<std::string> invokes{"invoke"};
  for (size_t i = 0; i < n; i++) {
    auto at = [&](size_t k) { return std::string(t[i+k].s); };
    bool reexport = at(0) == "export" && (at(1) == "{" || at(1) == "*" || (at(1) == "type" && at(2) == "{"));
    if ((i == 0 || t[i-1].s != ".") && ((at(0) == "import" && at(1) != ".") || reexport)) {
      JsImport im;
      im.line = t[i].line;
      size_t j = i+1;
      if (at(0) == "import" && at(1) == "(" && t[i+2].quoted()) {
        im.module = t[i+2].value();
        im.names.push_back("(dynamic)");
      } else if (at(0) == "import" && t[i+1].quoted()) {
        im.module = t[i+1].value();
      } else {
        bool braces = false;
        for (; j < n && j-i < 512 && t[j].s != "from" && t[j].s != ";"; j++) {
          auto s = t[j].s;
          if (s == "{") braces = true;
          else if (s == "}") braces = false;
          else if (s == "*") im.names.push_back("*");
          else if (word(s) && s != "type" && s != "as" && t[j-1].s != "as")
            im.names.push_back(braces ? std::string(s) : "default");
          if (s == "as" && t[j-1].s == "invoke" && word(t[j+1].s)) invokes.insert(std::string(t[j+1].s));
        }
        if (t[j].s == "from" && t[j+1].quoted()) im.module = t[j+1].value();
      }
      if (im.module.rfind("@tauri-apps/",0) == 0) imports.push_back(std::move(im));
      continue;
    }
    if (at(0) == "require" && at(1) == "(" && t[i+2].quoted()) {
      if (t[i+2].value().rfind("@tauri-apps/",0) == 0) imports.push_back({t[i+2].value(),{"(dynamic)"},t[i].line});
      continue;
    }
    if (at(0) == "__TAURI__" || at(0) == "__TAURI_INTERNALS__" || t[i].value() == "__TAURI__" ||
        t[i].value() == "__TAURI_INTERNALS__") {
      JsCall c;
      c.callee = "__TAURI__";
      c.first = t[i].quoted() ? "" : at(0);
      if (!t[i].quoted() && at(1) == "." && word(t[i+2].s)) c.first += "." + at(2);
      if (t[i].quoted()) c.first = t[i].value();
      c.line = t[i].line;
      calls.push_back(std::move(c));
      continue;
    }
    // Store files: load("x.json"), getStore("x.json"), Store.load("x.json"), new LazyStore("x.json").
    bool bare = i == 0 || t[i-1].s != ".";
    bool storeCall = ((at(0) == "load" || at(0) == "getStore") && (bare || (i >= 2 && t[i-2].s == "Store"))) ||
                     (at(0) == "LazyStore" && i && t[i-1].s == "new");
    if (storeCall && at(1) == "(" && t[i+2].quoted() && (t[i+3].s == "," || t[i+3].s == ")")) {
      calls.push_back({"store", t[i+2].value(), "", t[i].line});
      continue;
    }
    // Methods (emitter.emit) and declarations (function listen) are not calls of the Tauri API.
    bool event = events.count(at(0)) > 0 && (i == 0 || (t[i-1].s != "." && t[i-1].s != "function"));
    if (t[i].quoted() || (!event && !invokes.count(at(0))) || (at(1) != "(" && at(1) != "<")) continue;
    size_t j = i+1;
    if (at(1) == "<") while (j < n && j-i < 64 && t[j].s != "(") j++;
    if (t[j].s != "(") continue;
    JsCall c;
    c.callee = event ? at(0) : "invoke";
    c.line = t[i].line;
    bool simple = t[j+2].s == "," && (t[j+1].quoted() || word(t[j+1].s));
    if (t[j+1].quoted() && (t[j+2].s == "," || t[j+2].s == ")")) c.first = t[j+1].value();
    // emitTo(target, "name"): the second literal, when the first argument is simple.
    if (simple && t[j+3].quoted() && (t[j+4].s == "," || t[j+4].s == ")")) c.second = t[j+3].value();
    calls.push_back(std::move(c));
  }
}
}  // namespace tureen::cli::migration

namespace tureen::cli::migration {
// Frontend imports from @tauri-apps/* -> Tureen SDK. "mapped" means the
// migrator writes a local function for it (see kShims).
Mapping map_frontend(const std::string &module, const std::string &name) {
  // Modules with a shim in tureen-shim/: the shim headers are the mapping.
  std::string file = shim_file(module);
  if (!file.empty()) {
    if (const ShimRow *r = shim_row(module, name))
      return {r->status, "tureen-shim/" + file, r->note + (r->permission.empty() ? "" : " Grant " + r->permission + ".")};
    if (name == "*" || name == "default" || name == "(dynamic)")
      return {"partial", "tureen-shim/" + file, "Namespace or dynamic import of the shim: see its exports in the mapping table."};
    return {"manual", "", "Not exported by the Tureen shim " + file + ": port this call over @tureen/api."};
  }
  struct Row { const char *module, *name, *status, *tureen, *note; };
  static const std::initializer_list<Row> rows = {
    {"@tauri-apps/api/core", "invoke", "partial", "invoke", "Operation names need a module prefix: module.camelCase (--stubs)."},
    {"@tauri-apps/api/core", "Channel", "not-implemented", "", "No channels: emit events with rt.emit or return a stream id (open_stream)."},
    {"@tauri-apps/api/core", "convertFileSrc", "mapped", "assetUrl", "Returns assetUrl(path): tureen://app/__tureen/file (or the dev asset origin) with Range and an fs:read check."},
    {"@tauri-apps/api/core", "isTauri", "partial", "", "Check for globalThis.__tureen instead."},
    {"@tauri-apps/api/event", "once", "partial", "listen", "Call the unlisten function from the handler."},
    {"@tauri-apps/api/event", "emitTo", "partial", "event.emit", "event.emit takes an optional window label."},
    {"@tauri-apps/api/event", "TauriEvent", "not-implemented", "", "Window lifecycle events have Tureen names; see the event module."},
    {"@tauri-apps/api/mocks", "*", "partial", "tureen test", "Use app.mock(op, response) in tureen test."},
    {"@tauri-apps/api/window", "*", "partial", "window", "window.create/close/setTitle/setSize/focus/getInfo/list, the chrome fields, the close guard, startDragging, fullscreen and drag-drop phases; other controls are logged no-ops."},
    {"@tauri-apps/api/webviewWindow", "*", "partial", "window", "One WebView per window: use the window module."},
    {"@tauri-apps/api/webview", "*", "partial", "window", "One WebView per window: use the window module."},
    {"@tauri-apps/api/menu", "*", "partial", "menu", "Menus are item arrays for menu.setWindowMenu and menu.popup."},
    {"@tauri-apps/api/tray", "*", "partial", "tray", "tray.set with tooltip and items."},
    {"@tauri-apps/api/path", "*", "partial", "path", "Directories, join, resolve, BaseDirectory and the lexical helpers; directories without a Tureen equivalent reject."},
    {"@tauri-apps/api/app", "*", "partial", "app", "app.getInfo returns id, name, version and runtimeVersion."},
    {"@tauri-apps/api/image", "*", "not-implemented", "", "No image module."},
    {"@tauri-apps/api/dpi", "*", "not-implemented", "", "Sizes are plain numbers in window operations."},
    {"@tauri-apps/plugin-dialog", "open", "partial", "dialog.open", "Returns an array of paths, each a session grant for fs."},
    {"@tauri-apps/plugin-dialog", "save", "partial", "dialog.save", "Returns a path that becomes a session grant for fs."},
    {"@tauri-apps/plugin-fs", "*", "partial", "fs", "Calls with baseDir, file handles and watch over the fs module; needs fs scopes; no streams."},
    {"@tauri-apps/plugin-store", "*", "partial", "store", "store.get/set/delete/keys/clear by store name; no Store class or autosave."},
    {"@tauri-apps/plugin-http", "fetch", "partial", "http.fetch", "Returns { status, headers, body }, not a Response; no streaming."},
    {"@tauri-apps/plugin-notification", "*", "partial", "notification", "notification.show and permissionState."},
    {"@tauri-apps/plugin-os", "*", "partial", "os.info", "One asynchronous os.info() call returns platform, arch, version and locale; os.accentColor returns the system accent or null."},
    {"@tauri-apps/plugin-updater", "*", "partial", "updater", "updater.check and updater.install with signed manifests."},
    {"@tauri-apps/plugin-deep-link", "*", "partial", "deeplink", "deeplink.getCurrent and the deeplink event."},
    {"@tauri-apps/plugin-clipboard-manager", "*", "partial", "clipboard", "Text, HTML and PNG images."},
    {"@tauri-apps/plugin-opener", "*", "partial", "shell.open", "shell.open opens URLs and existing paths in fs:read; shell.reveal shows a path; openWith is ignored."},
    {"@tauri-apps/plugin-process", "relaunch", "not-implemented", "", "Restarting the app is not implemented."},
    {"@tauri-apps/plugin-shell", "Command", "partial", "process", "process.run/spawn with commands declared in modules.process; Command.sidecar rejects, so use the command name that migration declares for the sidecar."},
    {"@tauri-apps/plugin-shell", "open", "partial", "shell.open", "Only URLs allowed by the shell scope."},
    {"@tauri-apps/plugin-log", "attachConsole", "not-implemented", "", "Logs go to the runtime log; read them with tureen logs."},
  };
  for (const auto &r : rows)
    if (module == r.module && (name == r.name || std::string_view(r.name) == "*")) return {r.status, r.tureen, r.note};
  if (module.rfind("@tauri-apps/plugin-", 0) == 0) {
    Mapping m = map_plugin(module.substr(19));
    if (m.status == "mapped") m.status = "partial";
    return m;
  }
  return {"manual", "", "No mapping for this import: check the module catalog."};
}
}  // namespace tureen::cli::migration

namespace tureen::cli::migration {
namespace {
size_t find_ci(const std::string &s, std::string_view what, size_t from) {
  for (size_t i = from; i + what.size() <= s.size(); i++) {
    size_t k = 0;
    while (k < what.size() && std::tolower(static_cast<unsigned char>(s[i+k])) == what[k]) k++;
    if (k == what.size()) return i;
  }
  return std::string::npos;
}
}  // namespace

std::string script_blocks(const std::string &input) {
  std::string out(input.size(), ' ');
  auto keep = [&](size_t a, size_t b) { for (size_t i = a; i < b; i++) out[i] = input[i]; };
  for (size_t i = 0; i < input.size(); i++) if (input[i] == '\n') out[i] = '\n';
  // Astro frontmatter: code between the leading --- fences.
  if (input.rfind("---\n", 0) == 0 || input.rfind("---\r\n", 0) == 0) {
    size_t end = input.find("\n---", 3);
    if (end != std::string::npos) keep(3, end);
  }
  for (size_t pos = find_ci(input, "<script", 0); pos != std::string::npos; pos = find_ci(input, "<script", pos + 7)) {
    size_t open = input.find('>', pos);
    if (open == std::string::npos) break;
    std::string attrs = input.substr(pos, open - pos);
    size_t close = find_ci(input, "</script", open);
    if (close == std::string::npos) close = input.size();
    bool data = find_ci(attrs, "json", 0) != std::string::npos || find_ci(attrs, "importmap", 0) != std::string::npos;
    if (!data) keep(open + 1, close);
    pos = close;
  }
  return out;
}

bool patch_vite(const std::string &input, const std::string &spec, std::string &out, std::string &why) {
  if (input.find("withTureenShim") != std::string::npos) { why = "already wraps its config in withTureenShim"; return false; }
  if (input.find("module.exports") != std::string::npos) { why = "CommonJS config (module.exports)"; return false; }
  auto t = lex(input);
  size_t n = t.size() - 12, start = 0, count = 0;
  int depth = 0;
  for (size_t i = 0; i < n; i++) {
    auto s = t[i].s;
    if (s == "(" || s == "[" || s == "{") depth++;
    else if (s == ")" || s == "]" || s == "}") depth--;
    else if (depth == 0 && s == "export" && t[i+1].s == "default") { start = i + 2; count++; }
  }
  if (count != 1 || depth != 0) { why = count ? "unbalanced brackets or several default exports" : "no export default"; return false; }
  if (start >= n || t[start].s == "function" || t[start].s == "class" || t[start].s == "async") {
    why = "export default declares a function or class";
    return false;
  }
  size_t end = start;
  depth = 0;
  for (; end < n; end++) {
    auto s = t[end].s;
    if (s == "(" || s == "[" || s == "{") depth++;
    else if (s == ")" || s == "]" || s == "}") depth--;
    else if (depth == 0 && s == ";") break;
  }
  size_t last = end;  // first token after the expression
  if (end < n) last = end + 1;
  if (last < n) { why = "export default is not the last statement"; return false; }
  if (end == start) { why = "empty export default"; return false; }
  size_t a = t[start].pos, b = t[end-1].pos + t[end-1].s.size();
  out = "import { withTureenShim } from \"" + spec + "\";\n" + input.substr(0, a) + "withTureenShim(" +
        input.substr(a, b - a) + ")" + input.substr(b);
  return true;
}
}  // namespace tureen::cli::migration
