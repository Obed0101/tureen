// Inventory of a Tauri v2 backend for `tureen migrate --report` and
// `--stubs`: a lexical scan of Rust and Cargo files, mapping tables from
// Tauri plugins and permissions to Tureen modules, and generated operation
// skeletons. Nothing here runs project code or touches the filesystem.
#include "migrate.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <initializer_list>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>

namespace tureen::cli::migration {
namespace {
using S = std::string;

V str(S s) { return V::string(std::move(s)); }

// ---- Rust lexer ----------------------------------------------------------------------------

struct RTok {
  std::string_view s;
  size_t pos, line;
  char kind;  // w word, s string, c char, l lifetime, p punctuation
};
bool ident(unsigned char c) { return std::isalnum(c) || c == '_' || c >= 128; }

std::vector<RTok> lex_rust(std::string_view s) {
  std::vector<RTok> out;
  size_t line = 1;
  auto count = [&](size_t a, size_t b) {
    auto token = s.substr(a, b - a);
    line += static_cast<size_t>(std::count(token.begin(), token.end(), '\n'));
  };
  for (size_t i = 0; i < s.size();) {
    size_t start = i, ln = line;
    char c = s[i];
    char kind = 'p';
    if (std::isspace(static_cast<unsigned char>(c))) { if (c == '\n') line++; i++; continue; }
    if (s.compare(i, 2, "//") == 0) {
      i = s.find('\n', i);
      if (i == s.npos) i = s.size();
      continue;
    }
    if (s.compare(i, 2, "/*") == 0) {
      int depth = 0;
      while (i < s.size()) {
        if (s.compare(i, 2, "/*") == 0) { depth++; i += 2; }
        else if (s.compare(i, 2, "*/") == 0) { i += 2; if (--depth == 0) break; }
        else i++;
      }
      count(start, i);
      continue;
    }
    // Raw strings r"..", r#".."#, br"..", and byte or C strings b"..", c"..".
    size_t q = i;
    if ((c == 'b' || c == 'c') && i+1 < s.size() && (s[i+1] == 'r' || s[i+1] == '"')) q = i+1;
    if (s[q] == 'r' && q+1 < s.size() && (s[q+1] == '"' || s[q+1] == '#')) {
      size_t h = q+1;
      while (h < s.size() && s[h] == '#') h++;
      if (h < s.size() && s[h] == '"') {
        S close = "\"" + S(h-q-1, '#');
        size_t e = s.find(close, h+1);
        i = e == s.npos ? s.size() : e + close.size();
        count(start, i);
        out.push_back({s.substr(start, i-start), start, ln, 's'});
        continue;
      }
    }
    if (s[q] == '"' && (q == i || s[i] == 'b' || s[i] == 'c')) {
      i = q+1;
      while (i < s.size() && s[i] != '"') i += s[i] == '\\' ? 2 : 1;
      i = std::min(i+1, s.size());
      count(start, i);
      kind = 's';
    } else if (c == '\'' || (c == 'b' && i+1 < s.size() && s[i+1] == '\'')) {
      size_t j = c == 'b' ? i+2 : i+1;
      if (j < s.size() && s[j] == '\\') {
        j = s.find('\'', j+2);
        i = j == s.npos ? s.size() : j+1;
        kind = 'c';
      } else {
        size_t k = j+1;
        while (k < s.size() && (static_cast<unsigned char>(s[k]) & 0xC0) == 0x80) k++;
        if (k < s.size() && s[k] == '\'') { i = k+1; kind = 'c'; }
        else {
          i = j;
          while (i < s.size() && ident(s[i])) i++;
          kind = 'l';
        }
      }
    } else if (ident(c)) {
      while (i < s.size() && ident(s[i])) i++;
      // Raw identifiers: r#type.
      if (i == start+1 && c == 'r' && i+1 < s.size() && s[i] == '#' && ident(s[i+1])) {
        i++;
        while (i < s.size() && ident(s[i])) i++;
      }
      kind = 'w';
    } else if (s.compare(i, 2, "::") == 0 || s.compare(i, 2, "->") == 0 || s.compare(i, 2, "=>") == 0) {
      i += 2;
    } else {
      i++;
    }
    if (out.size() >= 200000) throw std::runtime_error("Rust token limit exceeded");
    out.push_back({s.substr(start, i-start), start, ln, kind});
  }
  for (int k = 0; k < 16; k++) out.push_back({{}, s.size(), line, 'p'});
  return out;
}

// Literal contents of a plain string token without escapes, else nullopt.
std::optional<S> literal(const RTok &t) {
  if (t.kind != 's' || t.s.size() < 2 || t.s.front() != '"' || t.s.find('\\') != std::string_view::npos) return std::nullopt;
  return S(t.s.substr(1, t.s.size()-2));
}

// Index of the token that closes the bracket at `i`, or `end`.
size_t closing(const std::vector<RTok> &t, size_t i, size_t end) {
  int depth = 0;
  for (size_t j = i; j < end; j++) {
    auto s = t[j].s;
    if (s == "(" || s == "[" || s == "{") depth++;
    else if (s == ")" || s == "]" || s == "}") {
      if (--depth == 0) return j;
    }
  }
  return end;
}

S join(const std::vector<RTok> &t, size_t a, size_t b) {
  S out;
  for (size_t i = a; i < b; i++) {
    bool w = !t[i].s.empty() && (ident(t[i].s.front()) || t[i].kind == 'l');
    bool prev = !out.empty() && (ident(out.back()) || out.back() == ',');
    if (w && prev) out += ' ';
    if (t[i].s == "->" || t[i].s == "=>") out += ' ';
    out += t[i].s;
    if (t[i].s == "->" || t[i].s == "=>") out += ' ';
  }
  return out;
}

S camel(const S &snake) {
  S out;
  bool up = false;
  for (char c : snake) {
    if (c == '_') { up = !out.empty(); continue; }
    out += up ? static_cast<char>(std::toupper(static_cast<unsigned char>(c))) : c;
    up = false;
  }
  return out;
}
S kebab(const S &snake) {
  S out;
  for (char c : snake) {
    if (c == '_') { if (!out.empty() && out.back() != '-') out += '-'; }
    else out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  while (!out.empty() && out.back() == '-') out.pop_back();
  return out;
}

// ---- Rust types -> definition schemas -------------------------------------------------------

struct TypeInfo {
  V schema = V::object();
  bool optional = false;
  S injected, base;
};

V typed(const char *type, const S &description = {}) {
  V v = V::object();
  v.set("type", str(type));
  if (!description.empty()) v.set("description", str(description));
  return v;
}

bool oneof(const S &x, std::initializer_list<const char *> list) {
  for (const char *s : list) if (x == s) return true;
  return false;
}

TypeInfo type_of(const std::vector<RTok> &t, size_t a, size_t b, int depth = 0) {
  TypeInfo info;
  while (a < b && (t[a].s == "&" || t[a].s == "mut" || t[a].kind == 'l' || t[a].s == "dyn" || t[a].s == "impl")) a++;
  if (a >= b || depth > 16) { info.schema = V::object(); return info; }
  if (t[a].s == "(") {
    info.base = "()";
    info.schema = a+1 < b && t[a+1].s == ")" ? typed("null") : typed("array", "Rust tuple " + join(t, a, b) + ".");
    return info;
  }
  if (t[a].s == "[") {
    size_t e = a+1, d = 0;
    for (; e < b; e++) {
      if (t[e].s == "<" || t[e].s == "(" || t[e].s == "[") d++;
      if ((t[e].s == ">" || t[e].s == ")" || t[e].s == "]") && d) { d--; continue; }
      if (!d && (t[e].s == ";" || t[e].s == "]")) break;
    }
    info.base = "[]";
    info.schema = typed("array");
    info.schema.set("items", type_of(t, a+1, e, depth+1).schema);
    return info;
  }
  // Path: a::b::Name<Args>
  size_t i = a;
  while (i+2 < b && t[i+1].s == "::") i += 2;
  info.base = S(t[i].s);
  std::vector<std::pair<size_t, size_t>> args;
  if (i+1 < b && t[i+1].s == "<") {
    size_t start = i+2, d = 0;
    for (size_t j = i+2; j < b; j++) {
      auto s = t[j].s;
      if (s == "<" || s == "(" || s == "[") d++;
      else if ((s == ">" || s == ")" || s == "]") && d) d--;
      else if (s == ">" && !d) { args.push_back({start, j}); break; }
      else if (s == "," && !d) { args.push_back({start, j}); start = j+1; }
    }
  }
  // Generic arguments that are lifetimes do not carry data.
  args.erase(std::remove_if(args.begin(), args.end(), [&](auto r) { return r.first < r.second && t[r.first].kind == 'l'; }),
             args.end());
  const S &n = info.base;
  auto inner = [&](size_t k) { return k < args.size() ? type_of(t, args[k].first, args[k].second, depth+1) : TypeInfo{}; };
  if (oneof(n, {"State", "AppHandle", "Window", "WebviewWindow", "Webview", "Request", "CommandScope", "GlobalScope",
                "Channel", "Invoke", "InvokeMessage"})) {
    info.injected = n;
    return info;
  }
  // chrono and time serialize dates as ISO 8601 / RFC 3339 strings.
  if (oneof(n, {"String", "str", "char", "OsString", "OsStr", "Url", "Uuid",
                "DateTime", "NaiveDateTime", "NaiveDate", "NaiveTime", "OffsetDateTime", "PrimitiveDateTime"}))
    info.schema = typed("string");
  else if (oneof(n, {"PathBuf", "Path"}))
    info.schema = typed("string", "Path: check it against an fs scope with Runtime::check_scope.");
  else if (n == "bool") info.schema = typed("boolean");
  else if (oneof(n, {"i8", "i16", "i32", "i64", "i128", "isize", "u8", "u16", "u32", "u64", "u128", "usize"}))
    info.schema = typed("integer");
  else if (oneof(n, {"f32", "f64"})) info.schema = typed("number");
  else if (n == "Option") { info = inner(0); info.optional = true; info.base = "Option"; }
  else if (oneof(n, {"Box", "Arc", "Rc", "Cow", "Json"})) { auto x = inner(0); info.schema = x.schema; }
  else if (oneof(n, {"Vec", "VecDeque", "HashSet", "BTreeSet", "IndexSet", "LinkedList"})) {
    info.schema = typed("array");
    info.schema.set("items", inner(0).schema);
  } else if (oneof(n, {"HashMap", "BTreeMap", "IndexMap"})) info.schema = typed("object", "Map with string keys.");
  else if (n == "Value") info.schema = V::object(), info.schema.set("description", str("Any JSON value."));
  else if (n == "Response") info.schema = typed("bytes");
  else info.schema = typed("object", "Rust type " + join(t, a, b) + ": declare its fields.");
  return info;
}

// ---- command parsing -----------------------------------------------------------------------

bool command_attr(const std::vector<RTok> &t, size_t a, size_t b, bool &snake, bool &async) {
  size_t k = a;
  if (t[k].s == "tauri" && t[k+1].s == "::") k += 2;
  if (t[k].s != "command" || (k+1 != b && t[k+1].s != "(")) return false;
  for (size_t j = k+1; j < b; j++) {
    if (t[j].s == "async") async = true;
    if (t[j].s == "rename_all" && t[j+1].s == "=" && literal(t[j+2]).value_or("") == "snake_case") snake = true;
  }
  return true;
}

void parse_fn(const std::vector<RTok> &t, size_t i, size_t n, const S &file, bool snake, bool attr_async,
              RustScan &out) {
  // i: the token after the attribute. Skip attributes and qualifiers up to `fn`.
  bool async = attr_async;
  size_t qual = i;
  for (size_t guard = 0; i < n && guard < 64 && t[i].s != "fn"; guard++) {
    if (t[i].s == "#" && t[i+1].s == "[") { i = closing(t, i+1, n) + 1; continue; }
    if (t[i].s == "pub" && t[i+1].s == "(") { i = closing(t, i+1, n) + 1; continue; }
    if (t[i].s == "async") async = true;
    if (!oneof(S(t[i].s), {"pub", "async", "unsafe", "extern", "const"}) && t[i].kind != 's') return;
    i++;
  }
  if (i >= n || t[i].s != "fn" || t[i+1].kind != 'w') return;
  RustCommand c;
  c.file = file;
  c.line = t[i].line;
  c.name = S(t[i+1].s);
  if (c.name.rfind("r#", 0) == 0) c.name = c.name.substr(2);
  c.async = async;
  c.snake = snake;
  size_t j = i+2;
  if (t[j].s == "<") {
    int d = 0;
    for (; j < n; j++) {
      if (t[j].s == "<") d++;
      if (t[j].s == ">" && --d == 0) break;
    }
    j++;
  }
  if (t[j].s != "(") return;
  size_t close = closing(t, j, n);
  if (close >= n) return;
  // Parameters split at top-level commas.
  size_t start = j+1;
  int d = 0;
  for (size_t k = j+1; k <= close; k++) {
    auto s = t[k].s;
    if (s == "<" || s == "(" || s == "[" || s == "{") d++;
    else if ((s == ">" || s == ")" || s == "]" || s == "}") && d) d--;
    if (!((s == "," && d == 0) || k == close) || k == start) { continue; }
    size_t colon = start;
    int dd = 0;
    for (; colon < k; colon++) {
      auto x = t[colon].s;
      if (x == "<" || x == "(" || x == "[") dd++;
      else if (x == ">" || x == ")" || x == "]") dd--;
      else if (x == ":" && !dd) break;
    }
    if (colon < k) {
      RustParam p;
      for (size_t m = start; m < colon; m++)
        if (t[m].kind == 'w' && t[m].s != "mut") p.name = S(t[m].s);
      if (p.name.rfind("r#", 0) == 0) p.name = p.name.substr(2);
      p.type = join(t, colon+1, k);
      auto info = type_of(t, colon+1, k);
      p.schema = info.schema;
      p.optional = info.optional;
      p.injected = info.injected;
      S bare = p.name;
      while (!bare.empty() && bare.front() == '_') bare.erase(0, 1);
      p.js = snake ? p.name : camel(bare);
      if (!p.name.empty() && p.name != "self") c.params.push_back(std::move(p));
    }
    start = k+1;
  }
  // Return type up to the body or a where clause.
  size_t r = close+1, body = r;
  if (t[r].s == "->") {
    body = r+1;
    int depth = 0;
    for (; body < n; body++) {
      auto s = t[body].s;
      if (s == "<" || s == "(" || s == "[") depth++;
      else if ((s == ">" || s == ")" || s == "]") && depth) depth--;
      else if (!depth && (s == "{" || s == "where" || s == ";")) break;
    }
    c.ret = join(t, r+1, body);
    auto info = type_of(t, r+1, body);
    c.result = info.schema;
    if (info.base == "Result") {
      c.fallible = true;
      size_t a = r+1;
      while (a+2 < body && t[a+1].s == "::") a += 2;
      // Result<T, E>: T and E at depth one.
      size_t s0 = a+2, depth1 = 0, comma = body;
      for (size_t m = a+2; m < body; m++) {
        auto x = t[m].s;
        if (x == "<" || x == "(" || x == "[") depth1++;
        else if ((x == ">" || x == ")" || x == "]") && depth1) depth1--;
        else if (x == "," && !depth1) { comma = m; break; }
      }
      size_t tend = comma < body ? comma : body-1;
      c.result = type_of(t, s0, tend).schema;
      c.error = comma < body ? join(t, comma+1, body-1) : "error";
      c.ret = join(t, s0, tend);
    }
  } else {
    c.result = typed("null");
  }
  c.signature = join(t, qual, close+1) + (c.ret.empty() && t[r].s != "->" ? "" : " -> " + join(t, r+1, body));
  out.commands.push_back(std::move(c));
}


// ---- serde structs and enums -----------------------------------------------------------------

S rename_case(const S &name, const S &rule, bool variant) {
  // Split snake_case fields or PascalCase variants into lowercase words.
  std::vector<S> words;
  S cur;
  for (char c : name) {
    if (c == '_') { if (!cur.empty()) words.push_back(cur); cur.clear(); continue; }
    if (variant && std::isupper(static_cast<unsigned char>(c)) && !cur.empty()) { words.push_back(cur); cur.clear(); }
    cur += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  if (!cur.empty()) words.push_back(cur);
  auto cap = [](S w) { if (!w.empty()) w[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(w[0]))); return w; };
  auto upper = [](S w) { for (char &c : w) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c))); return w; };
  S out;
  if (rule == "camelCase" || rule == "PascalCase") {
    for (size_t i = 0; i < words.size(); i++) out += (i == 0 && rule == "camelCase") ? words[i] : cap(words[i]);
  } else if (rule == "snake_case" || rule == "kebab-case" || rule == "SCREAMING_SNAKE_CASE" || rule == "SCREAMING-KEBAB-CASE") {
    char sep = rule.find('-') != S::npos ? '-' : '_';
    for (size_t i = 0; i < words.size(); i++) out += (i ? S(1, sep) : S()) + (rule[0] == 'S' ? upper(words[i]) : words[i]);
  } else if (rule == "lowercase") {
    for (auto &w : words) out += w;
  } else if (rule == "UPPERCASE") {
    for (auto &w : words) out += upper(w);
  } else {
    out = name;
  }
  return out;
}

// serde(...) settings of one attribute body between `[` and `]`.
struct SerdeAttr {
  S rename, rename_all;
  bool skip = false, def = false, flatten = false, untagged = false;
  S tag;
};
void serde_attr(const std::vector<RTok> &t, size_t a, size_t b, SerdeAttr &out) {
  if (t[a].s != "serde" || t[a+1].s != "(") return;
  for (size_t j = a+2; j < b; j++) {
    auto s = t[j].s;
    auto value = [&]() { return t[j+1].s == "=" ? literal(t[j+2]).value_or("") : S(); };
    if (s == "rename" && t[j+1].s == "=") out.rename = value();
    else if (s == "rename_all" && t[j+1].s == "=") out.rename_all = value();
    else if (s == "rename_all" && t[j+1].s == "(") {
      // rename_all(serialize = "..", deserialize = ".."): use deserialize, the direction of arguments.
      for (size_t k = j+2; k < b && t[k].s != ")"; k++)
        if (t[k].s == "deserialize" && t[k+1].s == "=") out.rename_all = literal(t[k+2]).value_or("");
    }
    else if (s == "skip" || s == "skip_deserializing") out.skip = true;
    else if (s == "default") out.def = true;
    else if (s == "flatten") out.flatten = true;
    else if (s == "untagged") out.untagged = true;
    else if (s == "tag" && t[j+1].s == "=") out.tag = value();
  }
}

void parse_type(const std::vector<RTok> &t, size_t i, size_t n, const S &file, const SerdeAttr &attr, RustScan &out) {
  // i: `struct` or `enum`.
  bool is_enum = t[i].s == "enum";
  if (t[i+1].kind != 'w') return;
  RustType rt;
  rt.name = S(t[i+1].s);
  rt.file = file;
  rt.line = t[i].line;
  rt.kind = S(t[i].s);
  size_t j = i+2;
  if (t[j].s == "<") {
    int d = 0;
    for (; j < n; j++) { if (t[j].s == "<") d++; if (t[j].s == ">" && --d == 0) break; }
    j++;
  }
  if (t[j].s == "where") while (j < n && t[j].s != "{" && t[j].s != ";") j++;
  S where = file + ":" + std::to_string(rt.line);
  if (!is_enum && t[j].s == "(") {
    // Tuple struct: a newtype serializes as its single field.
    size_t close = closing(t, j, n), d = 0, commas = 0;
    for (size_t k = j+1; k < close; k++) {
      if (t[k].s == "<" || t[k].s == "(" || t[k].s == "[") d++;
      else if ((t[k].s == ">" || t[k].s == ")" || t[k].s == "]") && d) d--;
      else if (t[k].s == "," && !d && k+1 < close) commas++;
    }
    size_t a = j+1;
    while (a < close && (t[a].s == "pub" || t[a].s == "crate")) a++;
    rt.schema = commas ? typed("array", "Rust tuple struct " + rt.name + " (" + where + ").") : type_of(t, a, close).schema;
    out.types.push_back(std::move(rt));
    return;
  }
  if (t[j].s != "{") return;
  size_t close = closing(t, j, n);
  if (close >= n) return;
  if (is_enum) {
    V names = V::array();
    bool unit = true;
    SerdeAttr va;
    for (size_t k = j+1; k < close; k++) {
      if (t[k].s == "#" && t[k+1].s == "[") {
        size_t c = closing(t, k+1, n);
        serde_attr(t, k+2, c, va);
        k = c;
        continue;
      }
      if (t[k].kind != 'w') continue;
      S variant(t[k].s);
      size_t e = k+1;
      if (t[e].s == "(" || t[e].s == "{") { unit = false; e = closing(t, e, n) + 1; }
      if (t[e].s == "=") while (e < close && t[e].s != ",") e++;
      if (!va.skip) names.push(str(!va.rename.empty() ? va.rename : rename_case(variant, attr.rename_all, true)));
      va = SerdeAttr{};
      k = e;
    }
    if (unit && !attr.untagged && attr.tag.empty()) {
      rt.schema = typed("string", "Rust enum " + rt.name + " (" + where + ").");
      rt.schema.set("enum", names);
    } else {
      rt.schema = V::object();
      rt.schema.set("description", str("Rust enum " + rt.name + " with data (" + where + "): variants " +
                                        json::write(names) + "; check its serde representation."));
    }
    out.types.push_back(std::move(rt));
    return;
  }
  V props = V::object(), required = V::array();
  SerdeAttr fa;
  bool flatten = false;
  for (size_t k = j+1; k < close; k++) {
    if (t[k].s == "#" && t[k+1].s == "[") {
      size_t c = closing(t, k+1, n);
      serde_attr(t, k+2, c, fa);
      k = c;
      continue;
    }
    if (t[k].s == "pub") {
      if (t[k+1].s == "(") k = closing(t, k+1, n);
      continue;
    }
    if (t[k].kind != 'w' || t[k+1].s != ":") continue;
    S field(t[k].s);
    if (field.rfind("r#", 0) == 0) field = field.substr(2);
    size_t e = k+2, d = 0;
    for (; e < close; e++) {
      auto x = t[e].s;
      if (x == "<" || x == "(" || x == "[") d++;
      else if ((x == ">" || x == ")" || x == "]") && d) d--;
      else if (x == "," && !d) break;
    }
    auto info = type_of(t, k+2, e);
    if (fa.flatten) flatten = true;
    else if (!fa.skip) {
      S key = !fa.rename.empty() ? fa.rename : rename_case(field, attr.rename_all, false);
      if (attr.rename_all.empty() && fa.rename.empty()) key = field;
      props.set(key, info.schema);
      if (!info.optional && !fa.def && !attr.def) required.push(str(key));
    }
    fa = SerdeAttr{};
    k = e;
  }
  rt.schema = typed("object", "Rust struct " + rt.name + " (" + where + ")" +
                                (flatten ? "; flattened fields are not listed." : "."));
  rt.schema.set("properties", props);
  if (!required.items().empty()) rt.schema.set("required", required);
  out.types.push_back(std::move(rt));
}

bool emit_method(std::string_view s) {
  return s == "emit" || s == "emit_to" || s == "emit_filter" || s == "emit_str" || s == "emit_str_to";
}
bool listen_method(std::string_view s) {
  return s == "listen" || s == "listen_any" || s == "once" || s == "once_any";
}

// ---- pretty JSON for generated files ---------------------------------------------------------

void pretty(S &out, const V &v, size_t indent) {
  S pad(indent*2, ' '), in((indent+1)*2, ' ');
  if (v.is_object() && !v.fields().empty()) {
    out += "{\n";
    for (size_t i = 0; i < v.fields().size(); i++) {
      out += in;
      json::write_string(out, v.fields()[i].first);
      out += ": ";
      pretty(out, v.fields()[i].second, indent+1);
      out += i+1 < v.fields().size() ? ",\n" : "\n";
    }
    out += pad + "}";
  } else if (v.is_array() && !v.items().empty()) {
    bool flat = true;
    for (auto &x : v.items()) flat = flat && x.is_string();
    out += flat ? "[" : "[\n";
    for (size_t i = 0; i < v.items().size(); i++) {
      if (!flat) out += in;
      pretty(out, v.items()[i], indent+1);
      if (i+1 < v.items().size()) out += flat ? ", " : ",\n";
    }
    out += flat ? "]" : "\n" + pad + "]";
  } else {
    json::write(out, v);
  }
}

constexpr std::array kKeywords = {"alignas","alignof","and","asm","auto","bool","break","case","catch","char","class","const",
  "continue","default","delete","do","double","else","enum","explicit","export","extern","false","float","for","friend",
  "goto","if","inline","int","long","mutable","namespace","new","noexcept","not","nullptr","operator","or","private",
  "protected","public","register","return","short","signed","sizeof","static","struct","switch","template","this",
  "throw","true","try","typedef","typeid","typename","union","unsigned","using","virtual","void","volatile","while",
  "r","rt","json","code","Request","Result"};
S cpp_ident(const S &name) {
  S out;
  for (char c : name) out += (std::isalnum(static_cast<unsigned char>(c)) || c == '_') ? c : '_';
  if (out.empty() || std::isdigit(static_cast<unsigned char>(out[0]))) out = "arg_" + out;
  for (const char *k : kKeywords) if (out == k) return out + "_";
  return out;
}

bool js_reserved(const S &name) {
  static const std::set<S> words = {"await", "break", "case", "catch", "class", "const", "continue", "debugger",
    "default", "delete", "do", "else", "enum", "export", "extends", "false", "finally", "for", "function", "if",
    "implements", "import", "in", "instanceof", "interface", "let", "new", "null", "package", "private", "protected",
    "public", "return", "static", "super", "switch", "this", "throw", "true", "try", "typeof", "var", "void", "while",
    "with", "yield", "arguments", "eval"};
  return words.count(name) > 0;
}

S ts_key(const S &k);
S ts_type(const V &schema, int depth = 0) {
  auto type = schema.get("type");
  S t = type && type->is_string() ? type->text() : "any";
  if (t == "string" && schema.get("enum") && schema.get("enum")->is_array() && !schema.get("enum")->items().empty()) {
    S out;
    for (auto &x : schema.get("enum")->items()) {
      if (!out.empty()) out += " | ";
      json::write_string(out, x.text());
    }
    return out;
  }
  if (t == "object" && schema.get("properties") && depth < 6) {
    auto props = schema.get("properties");
    std::set<S> req;
    if (auto r = schema.get("required")) for (auto &x : r->items()) req.insert(x.text());
    S out = "{ ";
    for (auto &f : props->fields())
      out += ts_key(f.first) + (req.count(f.first) ? ": " : "?: ") + ts_type(f.second, depth+1) + "; ";
    return out + "}";
  }
  if (t == "string") return "string";
  if (t == "integer" || t == "number") return "number";
  if (t == "boolean") return "boolean";
  if (t == "null") return "null";
  if (t == "array") return "Array<" + (schema.get("items") ? ts_type(*schema.get("items"), depth+1) : S("unknown")) + ">";
  if (t == "object") return "Record<string, unknown>";
  if (t == "bytes") return "Uint8Array | unknown";
  return "unknown";
}

S ts_key(const S &k) {
  bool plain = !k.empty() && !std::isdigit(static_cast<unsigned char>(k[0]));
  for (char c : k) plain = plain && (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$');
  if (plain) return k;
  S out;
  json::write_string(out, k);
  return out;
}

S comment(S text) {
  for (char &c : text) if (c == '\n' || c == '\r') c = ' ';
  for (size_t p = text.find("*/"); p != S::npos; p = text.find("*/", p)) text.replace(p, 2, "* /");
  return text;
}

// ---- permission and scope helpers -----------------------------------------------------------

void add_unique(V &list, const S &value) {
  for (auto &x : list.items()) if (x.text() == value) return;
  list.push(str(value));
}
void add_scope(V &scopes, const S &name, const char *which, const S &value) {
  if (!scopes.get(name)) scopes.set(name, V::object());
  // json::Value has no mutable lookup: rebuild the entry.
  V entry = *scopes.get(name), rebuilt = V::object();
  V list = entry.get(which) ? *entry.get(which) : V::array();
  add_unique(list, value);
  for (auto &f : entry.fields()) if (f.first != which) rebuilt.set(f.first, f.second);
  rebuilt.set(which, std::move(list));
  V next = V::object();
  for (auto &f : scopes.fields()) next.set(f.first, f.first == name ? rebuilt : f.second);
  scopes = std::move(next);
}

S scope_var(const S &dir) {
  static const std::initializer_list<std::pair<const char *, const char *>> vars = {
    {"appconfig", "$APPCONFIG"}, {"appdata", "$APPDATA"}, {"appcache", "$APPCACHE"}, {"applog", "$APPLOG"},
    {"home", "$HOME"}, {"document", "$DOCUMENT"}, {"download", "$DOWNLOAD"}, {"resource", "$RESOURCE"},
    {"temp", "$TEMP"}};
  for (auto &v : vars) if (dir == v.first) return v.second;
  return {};
}

// Tauri path variables that Tureen resolves the same way.
bool known_path_var(const S &path) {
  if (path.empty() || path[0] != '$') return true;
  for (const char *v : {"$APPCONFIG", "$APPDATA", "$APPCACHE", "$APPLOG", "$HOME", "$DOCUMENT", "$DOWNLOAD",
                        "$RESOURCE", "$TEMP"}) {
    S x = v;
    if (path.compare(0, x.size(), x) == 0 && (path.size() == x.size() || path[x.size()] == '/')) return true;
  }
  return false;
}

bool has(const S &s, const char *part) { return s.find(part) != S::npos; }

}  // namespace

// ---- public functions ----------------------------------------------------------------------

std::string op_name(const std::string &module, const std::string &rust_fn) {
  S name = rust_fn;
  while (!name.empty() && name.front() == '_') name.erase(0, 1);
  name = camel(name);
  if (name.empty() || name.size() > 100) return {};
  name[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(name[0])));
  if (name[0] < 'a' || name[0] > 'z') return {};
  for (char c : name) if (!std::isalnum(static_cast<unsigned char>(c))) return {};
  return module + "." + name;
}

bool builtin_module(const std::string &name) {
  static const std::set<S> names = {"app", "window", "event", "path", "os", "fs", "dialog", "clipboard", "shell",
    "notification", "menu", "tray", "shortcut", "process", "http", "websocket", "store", "sql", "deeplink", "dragdrop",
    "updater", "log", "devbridge", "dev", "test", "inspector", "session", "secrets", "transfer", "tureen"};
  return names.count(name) > 0;
}

std::string module_from_package(const std::string &package) {
  S out;
  for (char c : package) {
    unsigned char u = static_cast<unsigned char>(c);
    if (std::isalnum(u) && u < 128) out += static_cast<char>(std::tolower(u));
  }
  while (!out.empty() && std::isdigit(static_cast<unsigned char>(out[0]))) out.erase(0, 1);
  if (out.size() > 32) out.resize(32);
  return out.empty() || builtin_module(out) ? "backend" : out;
}

void scan_rust(const std::string &file, const std::string &input, RustScan &out) {
  auto t = lex_rust(input);
  size_t n = t.size()-16;
  std::set<S> seen;
  auto ref = [&](const char *kind, S name, size_t line, S detail = {}) {
    if (!std::string_view(kind).compare("emit") || !std::string_view(kind).compare("listen") ||
        seen.insert(S(kind) + "\n" + name + "\n" + detail).second)
      out.refs.push_back({kind, std::move(name), file, std::move(detail), line});
  };
  size_t attr_end = S::npos;
  bool serde = false;
  SerdeAttr attrs;
  for (size_t i = 0; i < n; i++) {
    auto s = t[i].s;
    if (s == "#" && (t[i+1].s == "[" || (t[i+1].s == "!" && t[i+2].s == "["))) {
      size_t open = t[i+1].s == "[" ? i+1 : i+2, close = closing(t, open, n);
      bool snake = false, async = false;
      if (close < n && command_attr(t, open+1, close, snake, async)) parse_fn(t, close+1, n, file, snake, async, out);
      if (attr_end == S::npos || attr_end + 1 != i) { serde = false; attrs = SerdeAttr{}; }
      if (close < n && t[open+1].s == "derive")
        for (size_t k = open+2; k < close; k++) serde = serde || t[k].s == "Serialize" || t[k].s == "Deserialize";
      if (close < n) serde_attr(t, open+1, close, attrs);
      attr_end = close;
      i = close < n ? close : n;
      continue;
    }
    if ((s == "struct" || s == "enum") && t[i].kind == 'w' && serde && attr_end != S::npos) {
      size_t j = i;
      while (j > attr_end + 1 && oneof(S(t[j-1].s), {"pub", "crate", "super", "self", "in", "(", ")"})) j--;
      if (j == attr_end + 1 && out.types.size() < 4096) parse_type(t, i, n, file, attrs, out);
      serde = false;
      continue;
    }
    if (s == "generate_handler" && t[i+1].s == "!" && (t[i+2].s == "[" || t[i+2].s == "(")) {
      size_t close = closing(t, i+2, n);
      for (size_t j = i+3; j < close; j++)
        if (t[j].kind == 'w' && (t[j+1].s == "," || j+1 == close)) {
          S name(t[j].s);
          ref("register", name.rfind("r#", 0) == 0 ? name.substr(2) : name, t[j].line);
        }
      i = close < n ? close : n;
      continue;
    }
    if (t[i].kind == 'w' && s.rfind("tauri_plugin_", 0) == 0 && s.size() > 13) {
      S name(s.substr(13));
      std::replace(name.begin(), name.end(), '_', '-');
      ref("plugin", name, t[i].line);
      continue;
    }
    bool method = i && t[i-1].s == "." && t[i+1].s == "(";
    if (method && (emit_method(s) || listen_method(s))) {
      // emit_to(target, "name", ...): the name is the second argument.
      size_t a = i+2;
      if (s == "emit_to" || s == "emit_str_to") {
        size_t d = 0;
        for (; a < n; a++) {
          auto x = t[a].s;
          if (x == "(" || x == "[" || x == "{") d++;
          else if ((x == ")" || x == "]" || x == "}") && d) d--;
          else if ((x == "," || x == ")") && !d) break;
        }
        a++;
      }
      auto name = literal(t[a]);
      bool whole = t[a+1].s == "," || t[a+1].s == ")";
      ref(emit_method(s) ? "emit" : "listen", name && whole ? *name : "(dynamic)", t[i].line, S(s));
      continue;
    }
    if (method && oneof(S(s), {"manage", "setup", "on_window_event", "on_menu_event", "on_tray_icon_event",
                               "on_page_load", "register_uri_scheme_protocol",
                               "register_asynchronous_uri_scheme_protocol", "invoke_system"})) {
      // A URI scheme handler is mapped by the scheme literal and by whether
      // its body reads local files; detail is "local\n<scheme>" or
      // "other\n<scheme>" (an empty scheme: not a literal).
      S detail;
      if (s == "register_uri_scheme_protocol" || s == "register_asynchronous_uri_scheme_protocol") {
        size_t close = closing(t, i + 1, n);
        auto scheme = i + 2 < close ? literal(t[i + 2]) : std::nullopt;
        bool local = false;
        for (size_t k = i + 2; k < close; k++) {
          auto x = t[k].s;
          if ((x == "fs" || x == "File" || x == "tokio") && t[k+1].s == "::") local = true;
          if (x == "read_to_end" || x == "read_to_string") local = true;
        }
        detail = S(local ? "local" : "other") + "\n" + scheme.value_or("");
      }
      ref("native", S(s), t[i].line, detail);
    } else if (s == "Builder" && i >= 2 && t[i-1].s == "::" && t[i-2].s == "plugin" && t[i+1].s == "::" &&
             t[i+2].s == "new" && t[i+3].s == "(")
      ref("native", "plugin::Builder " + literal(t[i+4]).value_or("(dynamic)"), t[i].line);
    else if (s == "Command" && t[i+1].s == "::" && (t[i+2].s == "new" || t[i+2].s == "new_sidecar")) {
      S detail;
      if (t[i+2].s == "new_sidecar" && t[i+3].s == "(") {
        detail = literal(t[i+4]).value_or("");
        for (char c : detail)
          if (static_cast<unsigned char>(c) < 0x20) { detail.clear(); break; }
        if (detail.size() > 64) detail.clear();
      }
      ref("native", "Command::" + S(t[i+2].s), t[i].line, detail);
    } else if (s == "fs" && (!i || t[i-1].s != ".") && t[i+1].s == "::" && t[i+2].kind == 'w')
      ref("native", "fs::" + S(t[i+2].s), t[i].line);
    else if (t[i].kind == 'w' && (s == "reqwest" || s == "rusqlite" || s == "sqlx" || s == "keyring") &&
             (t[i+1].s == "::" || (i && t[i-1].s == "use")))
      ref("native", S(s), t[i].line);
    else if (s == "async_runtime" && t[i+1].s == "::" && t[i+2].kind == 'w')
      ref("native", "async_runtime::" + S(t[i+2].s), t[i].line);
  }
}

std::string scan_cargo(const std::string &input, std::vector<CargoRef> &plugins) {
  S package, section;
  size_t line = 0, pos = 0;
  while (pos <= input.size()) {
    size_t eol = input.find('\n', pos);
    if (eol == S::npos) eol = input.size();
    S row = input.substr(pos, eol-pos);
    pos = eol+1;
    line++;
    size_t a = row.find_first_not_of(" \t");
    if (a == S::npos || row[a] == '#') continue;
    row = row.substr(a);
    while (!row.empty() && (row.back() == '\r' || row.back() == ' ' || row.back() == '\t')) row.pop_back();
    if (row[0] == '[') {
      size_t e = row.find(']');
      section = e == S::npos ? S() : row.substr(row[1] == '[' ? 2 : 1, e - (row[1] == '[' ? 2 : 1));
      // [dependencies.tauri-plugin-fs]
      size_t dot = section.rfind("dependencies.");
      if (dot != S::npos && section.compare(dot+13, 13, "tauri-plugin-") == 0)
        plugins.push_back({section.substr(dot+26), section.substr(0, dot+12), line});
      continue;
    }
    size_t eq = row.find('=');
    if (eq == S::npos) continue;
    S key = row.substr(0, eq);
    while (!key.empty() && (key.back() == ' ' || key.back() == '\t')) key.pop_back();
    if (key.size() > 2 && key.front() == '"' && key.back() == '"') key = key.substr(1, key.size()-2);
    size_t kdot = key.find('.');
    if (kdot != S::npos) key = key.substr(0, kdot);
    if (section == "package" && key == "name" && package.empty()) {
      size_t q1 = row.find('"', eq), q2 = q1 == S::npos ? S::npos : row.find('"', q1+1);
      if (q2 != S::npos) package = row.substr(q1+1, q2-q1-1);
    }
    bool deps = section.size() >= 12 && section.compare(section.size()-12, 12, "dependencies") == 0;
    if (deps && key.rfind("tauri-plugin-", 0) == 0 && key.size() > 13) plugins.push_back({key.substr(13), section, line});
  }
  return package;
}

Mapping map_plugin(const std::string &plugin) {
  struct Row { const char *name, *status, *tureen, *note; };
  static const std::initializer_list<Row> rows = {
    {"autostart", "not-implemented", "", "No autostart module."},
    {"barcode-scanner", "not-implemented", "", "No barcode scanner module."},
    {"biometric", "not-implemented", "", "No biometric module."},
    {"cli", "not-implemented", "", "Parse process arguments in a custom host; deeplink.getCurrent returns only deep-link URLs."},
    {"clipboard-manager", "partial", "clipboard", "Text, HTML and PNG on Linux, macOS and Windows (macOS VERIFIED)."},
    {"deep-link", "partial", "deeplink", "Schemes in modules.deeplink; registration with the OS at install time is not implemented."},
    {"dialog", "partial", "dialog", "dialog.open and dialog.save return paths that become session grants; the Tureen dialog.open/save operations accept persist: true. Linux, macOS and Windows (macOS VERIFIED)."},
    {"fs", "partial", "fs", "The fs shim keeps the Tauri calls, baseDir and file handles over the fs module; needs fs scopes; no streams."},
    {"geolocation", "not-implemented", "", "No geolocation module."},
    {"global-shortcut", "not-implemented", "", "System-wide shortcuts are not implemented; the shim only sees keys while the window has focus."},
    {"haptics", "not-implemented", "", "No haptics module."},
    {"http", "partial", "http", "The http shim returns a Response over http.fetch with an http URL scope; no streaming; Linux, macOS and Windows (macOS VERIFIED)."},
    {"localhost", "n.a.", "", "Packaged assets are served from tureen://app without a listener."},
    {"log", "mapped", "log", "The log shim keeps trace/debug/info/warn/error over log.write; no configurable targets."},
    {"nfc", "not-implemented", "", "No NFC module."},
    {"notification", "partial", "notification", "notification.show and permissionState on Linux, macOS and Windows (macOS VERIFIED)."},
    {"opener", "partial", "shell.open", "shell.open opens URLs and existing files or folders in fs:read, and shell.reveal shows them; openWith is ignored because Tureen never launches a program."},
    {"os", "partial", "os", "os.info, os.supports and os.accentColor; hostname is not implemented."},
    {"persisted-scope", "partial", "dialog grants", "The Tureen dialog.open/save operations accept persist: true and dragdrop.enable accepts grant \"persistent\"; dialog.listGrants and dialog.revokeGrant manage them. Automatic persistence of every fs scope change is not reproduced."},
    {"positioner", "not-implemented", "", "No positioner module."},
    {"process", "partial", "app", "app.exit; relaunch is not implemented."},
    {"shell", "partial", "process, shell.open", "process.run and process.spawn run commands declared in modules.process on Linux and macOS; bundle.externalBin covers sidecars and the frontend Command.sidecar call must use the declared command name; shell.open opens URLs."},
    {"single-instance", "partial", "deeplink", "modules.deeplink.singleInstance forwards deep links on Linux; macOS and Windows are not implemented."},
    {"sql", "not-implemented", "", "The sql module is planned, not implemented; use store, a process command or a native operation."},
    {"store", "mapped", "store", "The store shim keeps Store, LazyStore and load over the store module; data of the Tauri app is not imported."},
    {"stronghold", "not-implemented", "", "No secrets module; keep credentials in the OS store through a native operation or process command."},
    {"updater", "partial", "updater", "Signed manifests with rollback on Linux and macOS, and on Windows with a runtime that links OpenSSL; a prebuilt runtime without OpenSSL has no updater."},
    {"upload", "not-implemented", "", "No transfer module; http.fetch has no streaming."},
    {"websocket", "partial", "", "The websocket shim uses the WebView WebSocket API; allow the server in security.csp connect-src."},
    {"window-state", "mapped", "window", "When Cargo.toml, plugins.window-state or the window-state capability uses the plugin, migration sets \"state\": true on the windows so the runtime restores native position, size and maximized state; the shim's saveWindowState and restoreStateCurrent keep using localStorage, so do not call both."},
  };
  for (auto &r : rows) if (plugin == r.name) return {r.status, r.tureen, r.note};
  return {"manual", "", "Community or app plugin: port to TS over SDK modules, a process command or native operations."};
}

Mapping map_permission(const V &perm, V &permissions, V &scopes) {
  S id = perm.is_string() ? perm.text() : (perm.get("identifier") && perm.get("identifier")->is_string()
                                               ? perm.get("identifier")->text() : S());
  size_t colon = id.find(':');
  S plugin = colon == S::npos ? S() : id.substr(0, colon), action = colon == S::npos ? id : id.substr(colon+1);
  // deny-<x>: the Tureen permission that allow-<x> would grant goes to
  // capabilities[].deny. A deny is coarser than in Tauri, never weaker.
  size_t deny_at = action.find("deny-");
  if (deny_at != S::npos && (deny_at == 0 || action[deny_at-1] == ':')) {
    if (plugin.empty()) return {"manual", "", "App-defined deny rule: grants are withheld until it is reviewed."};
    V allow_perms = V::array(), allow_scopes = V::object();
    S allow_id = plugin + ":" + action.substr(0, deny_at) + "allow-" + action.substr(deny_at + 5);
    Mapping am = map_permission(V::string(allow_id), allow_perms, allow_scopes);
    if (am.status == "not-implemented" || am.status == "n.a.")
      return {"n.a.", "", "Denies a control that Tureen does not have."};
    if (allow_perms.items().empty() || am.status == "manual")
      return {"manual", "", "Deny rule without a Tureen permission: grants are withheld until it is reviewed."};
    S list;
    for (auto &x : allow_perms.items()) list += (list.empty() ? "" : " ") + x.text();
    return {"mapped", "deny " + list, "Goes to capabilities[].deny; it denies the whole Tureen permission, not one command."};
  }
  Mapping m{"mapped", "", ""};
  auto grant = [&](const char *p) { add_unique(permissions, p); m.tureen += S(m.tureen.empty() ? "" : " ") + p; };
  auto partial = [&](S note) { if (m.status == "mapped") m.status = "partial"; m.note = std::move(note); };
  auto missing = [&](S note) { m.status = "not-implemented"; m.note = std::move(note); };
  if (plugin == "core") {
    size_t c2 = action.find(':');
    S mod = c2 == S::npos ? action : action.substr(0, c2), act = c2 == S::npos ? S() : action.substr(c2+1);
    if (mod == "default") { grant("app:read"); grant("path:read"); grant("window:read"); grant("event:emit"); partial("core:default allows many reads; keep only what the app calls. Listening to events needs no permission."); }
    else if (mod == "window" || mod == "webview") {
      if (act == "allow-close" || act == "allow-destroy") grant("window:close");
      else if (act == "allow-create" || act == "allow-create-webview-window") grant("window:create");
      else if (act == "allow-set-title" || act == "allow-set-size" || act == "allow-set-focus" || act == "allow-show" ||
               act == "allow-hide") grant("window:modify");
      else if (act == "default" || act.rfind("allow-is-", 0) == 0 || act.rfind("allow-inner-", 0) == 0 ||
               act.rfind("allow-outer-", 0) == 0 || act == "allow-title" || act == "allow-scale-factor") {
        grant("window:read");
        partial("window.getInfo and window.list return label, title, size and visibility only.");
      } else missing("This window or webview control is not implemented.");
      if (mod == "webview" && m.status == "mapped") partial("One WebView per window; webview controls map to window.");
    } else if (mod == "event") {
      if (act == "allow-emit" || act == "allow-emit-to" || act == "default") { grant("event:emit"); m.note = "Grants event:emit; an event scope can restrict the names."; }
      else { m.status = "n.a."; m.note = "Listening needs no permission in Tureen."; }
    } else if (mod == "path") grant("path:read");
    else if (mod == "app") {
      if (act == "default" || act == "allow-version" || act == "allow-name" || act == "allow-tauri-version" ||
          act == "allow-identifier") grant("app:read");
      else missing("This app control is not implemented.");
    } else if (mod == "menu") { grant("menu:set"); partial("Menus are item arrays for menu.setWindowMenu and menu.popup."); }
    else if (mod == "tray") { grant("tray:set"); partial("tray.set with tooltip and items."); }
    else missing("No Tureen equivalent for core:" + mod + ".");
  } else if (plugin == "fs") {
    // fs:allow-<dir>-<read|write|meta>[-recursive] and fs:scope-<dir>[-recursive|-index]
    auto dir_rule = [&](const S &rest, bool allow) {
      bool recursive = rest.size() > 10 && rest.compare(rest.size()-10, 10, "-recursive") == 0;
      S core = recursive ? rest.substr(0, rest.size()-10) : rest;
      S kind;
      if (allow) {
        size_t dash = core.rfind('-');
        if (dash == S::npos) return false;
        kind = core.substr(dash+1);
        core = core.substr(0, dash);
        if (kind != "read" && kind != "write" && kind != "meta") return false;
      }
      bool index = !allow && core.size() > 6 && core.compare(core.size()-6, 6, "-index") == 0;
      if (index) core.resize(core.size()-6);
      S var = scope_var(core);
      if (var.empty()) {
        if (core.find('-') != S::npos || core.empty()) return false;
        missing("No Tureen scope variable for the Tauri " + core + " directory; use an absolute path scope.");
        return true;
      }
      if (allow) grant(kind == "write" ? "fs:write" : "fs:read");
      add_scope(scopes, "fs", "allow", index ? var : var + (recursive ? "/**" : "/*"));
      m.note = "Scope " + var + " suggested.";
      return true;
    };
    if ((action.rfind("scope-", 0) == 0 && dir_rule(action.substr(6), false)) ||
        (action.rfind("allow-", 0) == 0 && dir_rule(action.substr(6), true))) {
      // dir_rule already recorded the scope and any permission.
    }
    else if (action == "default") { grant("fs:read"); partial("fs:default allows reads in app directories; set an fs scope."); }
    else if (action.rfind("scope", 0) == 0) partial("Translate this scope into capabilities[].scopes.fs.");
    else if (has(action, "write") || has(action, "create") || has(action, "mkdir") || has(action, "remove") ||
             has(action, "rename") || has(action, "copy") || has(action, "truncate")) grant("fs:write");
    else if (has(action, "read") || has(action, "exists") || has(action, "stat") || has(action, "watch") ||
             has(action, "open") || has(action, "size") || has(action, "seek")) grant("fs:read");
    else missing("No matching fs permission.");
  } else if (plugin == "dialog") {
    if (action == "allow-open") grant("dialog:open");
    else if (action == "allow-save") grant("dialog:save");
    else if (action == "allow-message" || action == "allow-ask" || action == "allow-confirm") grant("dialog:message");
    else if (action == "default") { grant("dialog:open"); grant("dialog:save"); grant("dialog:message"); partial("Keep only the dialogs the app uses."); }
    else missing("No matching dialog permission.");
  } else if (plugin == "clipboard-manager") {
    if (action.rfind("allow-read", 0) == 0) grant("clipboard:read");
    else if (action.rfind("allow-write", 0) == 0) grant("clipboard:write");
    else missing("Clearing the clipboard is not implemented.");
    if (m.status == "mapped") partial("clipboard:read also covers HTML and images.");
  } else if (plugin == "opener" || (plugin == "shell" && action == "allow-open")) {
    if (action == "allow-open-url" || action == "allow-open-path" || action == "allow-reveal-item-in-dir" ||
        action == "allow-open" || action == "default") grant("shell:open");
    else missing("No matching opener permission.");
    if (action == "allow-open-path" || action == "allow-reveal-item-in-dir")
      partial("The path must also be in the fs:read scope.");
  } else if (plugin == "window-state") {
    if (action == "allow-save-window-state" || action == "allow-restore-state" || action == "default") {
      grant("window:read");
      grant("window:modify");
      partial("Migration sets \"state\": true when the plugin is detected, so the runtime restores native position, size and maximized state; these grants remain for window.setSize calls in the shim.");
    } else missing("No matching window-state permission.");
  } else if (plugin == "persisted-scope") {
    m.status = "n.a.";
    m.note = "Persistent grants are requested per dialog.open/save (persist: true) or dragdrop.enable (grant \"persistent\"); no separate permission.";
  } else if (plugin == "shell") {
    if (action == "allow-execute") grant("process:run");
    else if (action == "allow-spawn" || action == "allow-kill" || action == "allow-stdin-write") grant("process:spawn");
    else if (action == "default") grant("shell:open");
    if (m.tureen.empty()) missing("No matching process permission.");
    else partial("Declare each program in modules.process.commands with typed arguments; generic shell commands are not allowed.");
  } else if (plugin == "http") {
    grant("http:fetch");
    partial("Allowed URLs go to capabilities[].scopes.http.");
  } else if (plugin == "notification") grant("notification:show");
  else if (plugin == "store") {
    bool write = has(action, "set") || has(action, "delete") || has(action, "clear") || has(action, "reset") ||
                 has(action, "save") || has(action, "load");
    if (action == "default") { grant("store:read"); grant("store:write"); }
    else grant(write ? "store:write" : "store:read");
    partial("Named stores need capabilities[].scopes.store; the default store is \"default\".");
  } else if (plugin == "os") grant("os:read");
  else if (plugin == "log") grant("log:write");
  else if (plugin == "process") {
    if (action == "allow-exit" || action == "default") grant("app:exit");
    else missing("Restarting the app is not implemented.");
  } else if (plugin == "updater") {
    if (action == "allow-check") grant("updater:check");
    else if (action == "default") { grant("updater:check"); grant("updater:install"); }
    else grant("updater:install");
  } else if (plugin == "deep-link") {
    if (action == "allow-get-current" || action == "default") grant("deeplink:read");
    else missing("Registering schemes at run time is not implemented.");
  } else if (!plugin.empty()) {
    Mapping pm = map_plugin(plugin);
    if (pm.status == "not-implemented" || pm.status == "n.a.") return {pm.status, "", pm.note};
    m = {"manual", "", "Plugin permission without a mapping: review."};
  } else {
    m = {"manual", "", "App-defined permission: use the permission of the generated operation (--stubs)."};
  }
  // Object permissions carry scopes: { identifier, allow: [{ path | url }], deny: [...] }.
  if (perm.is_object()) {
    for (const char *which : {"allow", "deny"}) {
      auto list = perm.get(which);
      if (!list) continue;
      if (!list->is_array()) { partial("Unrecognized scope shape."); continue; }
      for (auto &rule : list->items()) {
        auto path = rule.get("path"), url = rule.get("url");
        if (path && path->is_string()) {
          add_scope(scopes, "fs", which, path->text());
          if (!known_path_var(path->text())) partial("Scope variable in " + path->text() + " has no Tureen equivalent.");
        } else if (url && url->is_string()) {
          add_scope(scopes, plugin == "http" ? "http" : "shell", which, url->text());
          partial("Check the URL pattern syntax against the Tureen scope rules.");
        } else partial("Scope entry needs manual translation.");
      }
    }
    for (auto &f : perm.fields())
      if (f.first != "identifier" && f.first != "allow" && f.first != "deny") partial("Unrecognized key " + f.first + ".");
  }
  if (m.note.empty() && m.status == "mapped") m.note = "Same capability in Tureen.";
  return m;
}

namespace {
// "Rust type models::Note<'a>: declare its fields." -> {"Note", "models"}:
// the name and the module just before it, if any.
std::pair<S, S> declared_name(const V &schema) {
  auto d = schema.get("description");
  if (!d || !d->is_string() || d->text().rfind("Rust type ", 0) != 0) return {};
  S x = d->text().substr(10), module;
  size_t end = x.find_first_of("<:");
  while (end != S::npos && x.compare(end, 2, "::") == 0) {
    S seg = x.substr(0, end);
    if (seg != "crate" && seg != "self" && seg != "super") module = seg;
    x = x.substr(end + 2);
    end = x.find_first_of("<:");
  }
  return {x.substr(0, end), module};
}

// "src-tauri/src/sampling.rs" and "src-tauri/src/sampling/mod.rs" -> "sampling"
S module_of(const S &file) {
  auto base = [](const S &p) { size_t k = p.rfind('/'); return k == S::npos ? p : p.substr(k + 1); };
  S name = base(file);
  if (name.size() > 3 && name.compare(name.size() - 3, 3, ".rs") == 0) name.resize(name.size() - 3);
  if (name != "mod") return name;
  size_t k = file.rfind('/');
  return k == S::npos ? S() : base(file.substr(0, k));
}

using Types = std::map<S, std::vector<const RustType *>>;

// A name declared in several modules resolves by its path (crate::sampling::Snapshot)
// or, without a path, to the declaration in the file that uses it.
const RustType *pick(const Types &types, const S &name, const S &module, const S &file) {
  auto it = types.find(name);
  if (name.empty() || it == types.end()) return nullptr;
  if (it->second.size() == 1) return it->second[0];
  const RustType *found = nullptr;
  for (auto *t : it->second) {
    bool match = module.empty() ? t->file == file : module_of(t->file) == module;
    if (match) {
      if (found) return nullptr;
      found = t;
    }
  }
  return found;
}

V resolve(const V &schema, const Types &types, const S &file, int depth) {
  auto [name, module] = declared_name(schema);
  if (depth < 4)
    if (auto *t = pick(types, name, module, file)) return resolve(t->schema, types, t->file, depth + 1);
  if (!schema.is_object()) return schema;
  V out = V::object();
  for (auto &f : schema.fields()) {
    if (f.first == "items") out.set(f.first, resolve(f.second, types, file, depth + 1));
    else if (f.first == "properties") {
      V props = V::object();
      for (auto &p : f.second.fields()) props.set(p.first, resolve(p.second, types, file, depth + 1));
      out.set(f.first, std::move(props));
    } else out.set(f.first, f.second);
  }
  return out;
}
}  // namespace

void resolve_types(RustScan &scan) {
  Types types;
  for (auto &t : scan.types) types[t.name].push_back(&t);
  for (auto &c : scan.commands) {
    for (auto &p : c.params) p.schema = resolve(p.schema, types, c.file, 0);
    c.result = resolve(c.result, types, c.file, 0);
  }
}

std::string commands_ts(const std::vector<RustCommand> &commands, bool native) {
  S out = "// Written by `tureen migrate` from the #[tauri::command] functions of this\n"
          "// project. invoke(\"name\", args) in tureen-shim/core.ts calls the entry\n"
          "// with the same name. Port each body to TypeScript over @tureen/api";
  out += native ? ",\n// or keep it in `native` to call the operation generated by --stubs.\n"
                : ";\n// `tureen migrate --stubs` generates native operations instead.\n";
  out += "// `tureen migrate --check` lists the entries that still call notPorted.\n"
         "import type { Handler } from \"./internal.js\";\n"
         "import { unsupported } from \"./internal.js\";\n\n"
         "// eslint-disable-next-line @typescript-eslint/no-unused-vars\n"
         "const notPorted = (command: string, where: string, _args: unknown): Promise<never> =>\n"
         "  Promise.reject(unsupported(`invoke(\"${command}\")`, `port the Rust command at ${where} to tureen-shim/commands.ts`, \"commands\"));\n";
  S entries, ops;
  std::set<S> seen;
  for (const auto &c : commands) {
    if (!seen.insert(c.name).second) continue;
    S iface = camel(c.name);
    if (iface.empty()) continue;
    iface[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(iface[0])));
    iface += "Args";
    out += "\n/** " + comment(c.file) + ":" + std::to_string(c.line) + ": " + comment(c.signature) + " */\n";
    out += "export interface " + iface + " {\n";
    for (const auto &p : c.params)
      if (p.injected.empty()) out += "  " + ts_key(p.js) + (p.optional ? "?: " : ": ") + ts_type(p.schema) + ";\n";
    out += "}\n";
    S where = c.file + ":" + std::to_string(c.line);
    S key;
    json::write_string(key, c.name);
    S loc;
    json::write_string(loc, where);
    if (native && !c.op.empty()) {
      S op;
      json::write_string(op, c.op);
      ops += "  " + key + ": " + op + ",\n";
    } else {
      entries += "  // Returns " + comment(ts_type(c.result)) + (c.fallible ? "; Err(" + comment(c.error) + ") rejects" : S()) +
                 ".\n  " + key + ": (args) => notPorted(" + key + ", " + loc + ", args as unknown as " + iface + "),\n";
    }
  }
  out += "\nexport const commands: Record<string, Handler> = {\n" + entries + "};\n";
  out += "\n// Commands served by native operations (tureen-port/, written by --stubs).\n"
         "export const native: Record<string, string> = {\n" + ops + "};\n";
  return out;
}

std::map<std::string, std::string> stubs(const std::string &module, const std::vector<RustCommand> &commands) {
  V defs = V::object(), perms = V::object(), ops = V::array();
  S cpp, ts;
  cpp = "// Generated by `tureen migrate --stubs` from the Tauri commands of this project.\n"
        "// Each handler fails with E_UNSUPPORTED until its TODO is ported.\n"
        "//\n"
        "// The prebuilt runtime does not load app code yet. Register these handlers\n"
        "// in a custom host that links the Tureen runtime, as the apps in\n"
        "// runtime/apps do, and copy ops/" + module + ".json to runtime/ops before\n"
        "// running the generate target so that arguments are validated and the\n"
        "// permissions apply before a handler runs. In `tureen dev` and `tureen test`\n"
        "// use app.mock(\"" + module + ".<op>\", ...) until then.\n"
        "#include <cstdint>\n#include <cstdlib>\n#include <string>\n\n#include \"runtime.h\"\n\n"
        "namespace " + module + "_ops {\nusing tureen::Request;\nusing tureen::Result;\n"
        "namespace json = tureen::json;\nnamespace code = tureen::code;\n\n"
        "// Argument `key`, or null when absent. With the definition in runtime/ops\n"
        "// the runtime has validated types and required keys before the call.\n"
        "inline const json::Value &arg(const Request &r, const char *key) {\n"
        "  static const json::Value absent;\n  const json::Value *v = r.args.get(key);\n  return v ? *v : absent;\n}\n\n"
        "void register_ops(tureen::Runtime &rt) {\n";
  ts = "// Generated by `tureen migrate --stubs`: typed calls of the operations in\n"
       "// tureen-port/ops/" + module + ".json. Import these instead of calling invoke.\n"
       "import { invoke, type CallOptions } from \"@tureen/api\";\n";
  std::set<S> used;
  for (const auto &c : commands) {
    if (c.op.empty() || !used.insert(c.op).second) continue;
    S fn = c.op.substr(module.size()+1), tsfn = js_reserved(fn) ? fn + "Op" : fn, perm = module + ":" + kebab(c.name);
    if (perms.get(perm)) continue;
    perms.set(perm, str("Call " + c.name + ", ported from " + c.file + "."));
    V params = V::object(), param_props = V::object(), required = V::array();
    params.set("type", str("object"));
    for (const auto &p : c.params) {
      if (!p.injected.empty() || param_props.get(p.js)) continue;
      param_props.set(p.js, p.schema);
      if (!p.optional) required.push(str(p.js));
    }
    params.set("properties", param_props);
    if (!required.items().empty()) params.set("required", required);
    V op = V::object();
    op.set("op", str(c.op));
    op.set("summary", str("Ported from " + c.file + ":" + std::to_string(c.line) + " (" + c.name + ")."));
    op.set("params", params);
    op.set("result", c.result.is_object() ? c.result : typed("null"));
    op.set("permission", str(perm));
    op.set("platforms", [] { V p = V::array(); for (auto x : {"linux", "windows", "macos"}) p.push(str(x)); return p; }());
    if (c.async) op.set("blocking", V::boolean(true));
    op.set("since", str("0.1.0"));
    op.set("stability", str("experimental"));
    ops.push(std::move(op));

    // C++ handler.
    cpp += "  // " + comment(c.file) + ":" + std::to_string(c.line) + "\n  // " + comment(c.signature) + "\n";
    cpp += S("  rt.register_op(\"") + c.op + "\", tureen::OpOptions{" + (c.async ? "true, 0" : "") + "}, [&rt](Request &r) {\n";
    if (c.async) cpp += "    // async in Rust: runs on the task pool; respond() is thread-safe.\n";
    else cpp += "    // Synchronous in Rust: runs on the main thread, as in Tauri. Keep it short.\n";
    S unused = "    (void)rt;\n";
    for (const auto &p : c.params) {
      S v = cpp_ident(p.name);
      if (!p.injected.empty()) {
        if (p.injected == "State") cpp += "    // " + comment(p.type) + ": keep this state in an object owned by the host and capture it.\n";
        else if (p.injected == "AppHandle") cpp += "    // " + comment(p.type) + ": use rt (rt.emit, rt.windows, rt.submit).\n";
        else if (p.injected == "Channel")
          cpp += "    // " + comment(p.type) + ": no channels; send progress with rt.emit(r.window_id, \"" + module +
                 "." + camel(p.name) + "\", payload) or return a stream id from rt.open_stream.\n";
        else if (p.injected == "Request") cpp += "    // " + comment(p.type) + ": raw bytes arrive in r.body (invokeBinary).\n";
        else cpp += "    // " + comment(p.type) + ": the calling window is r.window_id; see rt.window_info(r.window_id).\n";
        continue;
      }
      auto type = p.schema.get("type");
      S t = type && type->is_string() ? type->text() : "any";
      S key = p.js;
      S get = "arg(r, \"" + key + "\")";
      if (p.optional) cpp += "    const json::Value &" + v + " = " + get + ";  // optional " + t + ": check is_null()\n";
      else if (t == "string") cpp += "    const std::string &" + v + " = " + get + ".text();\n";
      else if (t == "integer") cpp += "    int64_t " + v + " = " + get + ".as_int().value_or(0);\n";
      else if (t == "number") cpp += "    double " + v + " = std::strtod(" + get + ".text().c_str(), nullptr);\n";
      else if (t == "boolean") cpp += "    bool " + v + " = " + get + ".as_bool();\n";
      else cpp += "    const json::Value &" + v + " = " + get + ";  // " + t + "\n";
      if (auto props = p.schema.get("properties"))
        for (auto &f : props->fields())
          cpp += "    //   " + v + ".get(\"" + comment(f.first) + "\"): " + comment(ts_type(f.second)) + "\n";
      unused += "    (void)" + v + ";\n";
    }
    auto rt = c.result.get("type");
    S result = rt && rt->is_string() ? rt->text() : "any", hint;
    if (result == "null") hint = "Result::ok()";
    else if (result == "string") hint = "Result::ok(json::Value::string(...))";
    else if (result == "integer") hint = "Result::ok(json::Value::number(int64_t{...}))";
    else if (result == "number") hint = "Result::ok(json::Value::number_token(std::to_string(...)))";
    else if (result == "boolean") hint = "Result::ok(json::Value::boolean(...))";
    else if (result == "array") hint = "Result::ok(list) with json::Value::array() and push()";
    else if (result == "bytes") hint = "Result::binary(std::string(...))";
    else hint = "Result::ok(value) with json::Value::object() and set()";
    cpp += unused;
    cpp += "    // TODO: port the body of " + c.name + ". On success respond with " + hint + ".\n";
    if (auto props = c.result.get("properties")) {
      cpp += "    //   json::Value out = json::Value::object();\n";
      for (auto &f : props->fields())
        cpp += "    //   out.set(\"" + comment(f.first) + "\", ...);  // " + comment(ts_type(f.second)) + "\n";
    }
    if (c.fallible)
      cpp += "    // Err(" + comment(c.error) + ") becomes Result::error(code::kIo, message) or another E_ code.\n";
    cpp += "    r.responder.respond(Result::error(code::kUnsupported, \"" + c.op + " is not ported yet\"));\n  });\n";

    // TypeScript wrapper.
    S iface = fn;
    iface[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(iface[0])));
    iface += "Params";
    ts += "\nexport interface " + iface + " {\n";
    for (const auto &p : c.params)
      if (p.injected.empty()) ts += "  " + ts_key(p.js) + (p.optional ? "?: " : ": ") + ts_type(p.schema) + ";\n";
    ts += "}\n\n/** Ported from " + comment(c.file) + ":" + std::to_string(c.line) + " (" + comment(c.name) + "). */\n";
    S ret = ts_type(c.result);
    bool none = true;
    for (const auto &p : c.params) none = none && !p.injected.empty();
    ts += "export function " + tsfn + "(params: " + iface + (none ? " = {}" : "") + ", options?: CallOptions): Promise<" + ret + "> {\n" +
          "  return invoke<" + ret + ">(\"" + c.op + "\", params, options);\n}\n";
  }
  cpp += "}\n}  // namespace " + module + "_ops\n";
  if (ops.items().empty()) return {};
  defs.set("module", str(module));
  defs.set("summary", str("Commands ported from the Tauri backend by tureen migrate --stubs."));
  defs.set("tier", str("opt"));
  defs.set("permissions", perms);
  defs.set("ops", ops);
  S json;
  pretty(json, defs, 0);
  return {{"tureen-port/ops/" + module + ".json", json + "\n"},
          {"tureen-port/native/" + module + "_ops.cpp", cpp},
          {"tureen-port/src/" + module + ".ts", ts}};
}
}  // namespace tureen::cli::migration
