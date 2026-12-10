#include "migrate.h"

#include <algorithm>
#include <cctype>
#include <set>
#include <stdexcept>
#include <string_view>

namespace tureen::cli::migration {
void Plan::note(const std::string &file, size_t line, std::string item, std::string action, bool mapped) {
  finding_bytes += file.size() + item.size() + action.size();
  if (findings.items().size() >= 16000 || finding_bytes > (8u << 20))
    throw std::runtime_error("migration report exceeds size or finding limit");
  V row = V::object();
  row.set("file", V::string(file));
  row.set("line", V::number(line));
  row.set("item", V::string(std::move(item)));
  row.set("action", V::string(std::move(action)));
  row.set("status", V::string(mapped ? "mapped" : "manual"));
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
      line += std::count(s.begin()+start,s.begin()+i,'\n');
      continue;
    }
    if (c == '"' || c == '\'' || c == '`') {
      while (i < s.size()) {
        char ch = s[i++];
        if (ch == c) break;
        if (ch == '\\' && i < s.size()) i++;
      }
      line += std::count(s.begin()+start,s.begin()+i,'\n');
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
    if (t[j].s!="from" || !t[++j].quoted()) return i;
  }
  return t[j+1].s==";" ? j+2 : i;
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
  std::set<std::string> invokes{"invoke"};
  // Ambient modules can contain import declarations, but not function bodies.
  for (auto suffix : {std::string_view(".d.ts"),std::string_view(".d.mts"),std::string_view(".d.cts")})
    if (file.size()>=suffix.size() && file.compare(file.size()-suffix.size(),suffix.size(),suffix)==0) prefix=n;
  bool clipboardAliasFree = input.find("tureenClipboard") == input.npos && input.find('\\') == input.npos;
  for (size_t i = 0; i < n; i++) {
    auto at = [&](size_t k) { return t[i+k].s; };
    auto note = [&](std::string item, std::string action, bool mapped = false) {
      p.note(file,t[i].line,std::move(item),std::move(action),mapped);
    };
    if (tauri && at(0) == "invoke" && at(1) == "as") invokes.insert(t[i+2].value());
    if (tauri && invokes.count(t[i].value()) && (at(1) == "(" || at(1) == "<")) {
      size_t j = i+1;
      if (at(1) == "<") while (j < n && j-i < 64 && t[j].s != "(") j++;
      note("invoke " + (t[j].s == "(" && t[j+1].quoted() && (t[j+2].s=="," || t[j+2].s==")")
                            ? t[j+1].value() : "(dynamic)"),
           "Port the command handler and verify its arguments and result.");
    }
    // Only rewrite a prefix of unambiguous, complete static import declarations.
    bool preamble = tauri && i == prefix && at(0) == "import";
    if (preamble) prefix = next_import(t,i,n);
    if (preamble && at(1) == "{" && at(3) == "}" && at(4) == "from" &&
        t[i+5].quoted() && at(6) == ";") {
      std::string mod = t[i+5].value(), replacement;
      size_t begin = t[i+5].pos, end = begin+at(5).size();
      if (mod == "@tauri-apps/api/core" && at(2) == "invoke") replacement = "\"@tureen/api\"";
      if (mod == "@tauri-apps/plugin-clipboard-manager" && at(2) == "readText" && clipboardAliasFree) {
        clipboardAliasFree = false;
        // Preserve comments, local binding and function hoisting.
        begin = t[i+2].pos; end = t[i+6].pos+1;
        replacement = "clipboard as tureenClipboard" + input.substr(begin+8,t[i+5].pos-begin-8) +
                      "\"@tureen/api\"" + input.substr(t[i+5].pos+at(5).size(),end-t[i+5].pos-at(5).size()) +
                      "\nfunction readText() { return tureenClipboard.readText(); }";
      }
      if (!replacement.empty()) {
        changed.append(input,copied,begin-copied); changed += replacement; copied = end;
        note(mod + " " + t[i+2].value(),"Import from @tureen/api; review permissions.",true);
        i += 6;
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
        for (size_t j=i+6; j<n && j-i<4096; j++) {
          auto s=t[j].s;
          if (depth==1 && (t[j-1].s=="{" || t[j-1].s==",") && (t[j+1].s==":" || t[j+1].s=="("))
            p.note(file,t[j].line,t[i+4].value()+"."+t[j].value(),"Port preload API member and validate its inputs.");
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
    size_t j = i+3;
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
