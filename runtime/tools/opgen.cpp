// tureen-opgen: generates code and docs from operation definitions (ADR 0008).
//
//   tureen-opgen <repo-root>
//
// Reads runtime/ops/*.json and writes:
//   runtime/src/generated/ops.cpp   static OpSpec tables for the runtime
//   sdk/api/src/<module>.ts         typed functions for @tureen/api
//   docs/reference/<module>.md      reference docs, plus README.md
//   docs/reference/operations.json  JSON Schema per operation (CLI, MCP)
// Output is deterministic: modules and operations keep file order, files
// are read in name order. Exit codes: 0 ok, 1 invalid definitions, 2 usage
// or I/O error.
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "json.h"

namespace fs = std::filesystem;
using tureen::json::Value;

namespace {

// ---- definitions --------------------------------------------------------------------------

struct Schema {
  std::string type;  // any, null, boolean, integer, number, string, object, array
  std::string format, description;
  std::vector<std::string> enums;
  bool has_min = false, has_max = false;
  int64_t min = 0, max = 0;
  uint32_t max_length = 0, max_items = 0;
  std::unique_ptr<Schema> items;
  std::vector<std::pair<std::string, std::unique_ptr<Schema>>> props;
  std::set<std::string> required;
};

struct Op {
  std::string op, name, summary, permission, since, stability;
  std::string scope_name, scope_kind, scope_param;
  bool scope_required = false, blocking = false, body = false;
  std::vector<std::string> platforms;
  std::unique_ptr<Schema> params, result;
};

struct Event {
  std::string name, summary;
  std::unique_ptr<Schema> payload;
};

struct Module {
  std::string name, summary, tier, file;
  std::vector<std::pair<std::string, std::string>> permissions;
  std::vector<Op> ops;
  std::vector<Event> events;
};

struct Error {
  std::string msg;
};

[[noreturn]] void fail(const std::string &where, const std::string &msg) { throw Error{where + ": " + msg}; }

void only_keys(const Value &v, const std::string &where, std::initializer_list<const char *> keys) {
  for (const auto &kv : v.fields()) {
    bool ok = false;
    for (const char *k : keys) ok = ok || kv.first == k;
    if (!ok) fail(where + "." + kv.first, "unknown key");
  }
}

const std::string &str(const Value &v, const char *key, const std::string &where, bool required = true) {
  static const std::string empty;
  const Value *x = v.get(key);
  if (!x) {
    if (required) fail(where + "." + key, "required");
    return empty;
  }
  if (!x->is_string() || x->text().empty()) fail(where + "." + key, "expected a non-empty string");
  return x->text();
}

// `bytes` is allowed only as the whole result of an operation: the reply then
// travels on the byte channel.
std::unique_ptr<Schema> parse_schema(const Value &v, const std::string &where, bool in_params, bool allow_bytes = false) {
  if (!v.is_object()) fail(where, "expected a schema object");
  only_keys(v, where, {"type", "format", "description", "enum", "minimum", "maximum", "maxLength", "maxItems", "items",
                       "properties", "required"});
  auto s = std::make_unique<Schema>();
  s->type = v.get("type") ? str(v, "type", where) : "any";
  static const std::set<std::string> kTypes = {"any", "null", "boolean", "integer", "number", "string", "object", "array"};
  if (!kTypes.count(s->type) && !(allow_bytes && s->type == "bytes"))
    fail(where + ".type", "unknown type \"" + s->type + "\" (bytes are only allowed as the whole result)");
  s->description = str(v, "description", where, false);
  s->format = str(v, "format", where, false);
  if (!s->format.empty()) {
    static const std::set<std::string> kFormats = {"tureen-path", "url", "app-url", "window-label", "event-name"};
    if (s->type != "string" || !kFormats.count(s->format)) fail(where + ".format", "unknown format or not a string");
  }
  if (const Value *e = v.get("enum")) {
    if (s->type != "string" || !e->is_array() || e->items().empty()) fail(where + ".enum", "expected strings");
    for (const auto &x : e->items()) {
      if (!x.is_string()) fail(where + ".enum", "expected strings");
      s->enums.push_back(x.text());
    }
  }
  auto int_key = [&](const char *k, int64_t &out) {
    const Value *x = v.get(k);
    if (!x) return false;
    auto n = x->as_int();
    if (!n) fail(where + "." + k, "expected an integer");
    out = *n;
    return true;
  };
  int64_t tmp = 0;
  s->has_min = int_key("minimum", s->min);
  s->has_max = int_key("maximum", s->max);
  if ((s->has_min || s->has_max) && s->type != "integer") fail(where, "minimum and maximum apply to integers");
  if (int_key("maxLength", tmp)) {
    if (s->type != "string" || tmp <= 0 || tmp > (1 << 30)) fail(where + ".maxLength", "invalid");
    s->max_length = static_cast<uint32_t>(tmp);
  }
  if (int_key("maxItems", tmp)) {
    if (s->type != "array" || tmp <= 0 || tmp > (1 << 30)) fail(where + ".maxItems", "invalid");
    s->max_items = static_cast<uint32_t>(tmp);
  }
  if (const Value *it = v.get("items")) {
    if (s->type != "array") fail(where + ".items", "only for arrays");
    s->items = parse_schema(*it, where + ".items", in_params);
  }
  if (const Value *p = v.get("properties")) {
    if (s->type != "object" || !p->is_object()) fail(where + ".properties", "only for objects");
    for (const auto &kv : p->fields()) s->props.emplace_back(kv.first, parse_schema(kv.second, where + ".properties." + kv.first, in_params));
  }
  if (const Value *r = v.get("required")) {
    if (s->type != "object" || !r->is_array()) fail(where + ".required", "expected an array of property names");
    for (const auto &x : r->items()) {
      bool found = false;
      for (const auto &pp : s->props) found = found || (x.is_string() && pp.first == x.text());
      if (!found) fail(where + ".required", "names an undeclared property");
      s->required.insert(x.text());
    }
  }
  return s;
}

Module parse_module(const fs::path &file) {
  std::ifstream in(file, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  tureen::json::Limits lim;
  lim.max_bytes = 4u << 20;
  auto pr = tureen::json::parse(ss.str(), lim);
  std::string where = file.filename().string();
  if (!pr.ok()) fail(where, "not valid JSON (or duplicate keys)");
  const Value &v = pr.value;
  if (!v.is_object()) fail(where, "expected an object");
  only_keys(v, where, {"module", "summary", "tier", "permissions", "ops", "events"});
  Module m;
  m.file = where;
  m.name = str(v, "module", where);
  m.summary = str(v, "summary", where);
  m.tier = str(v, "tier", where);
  if (where != m.name + ".json") fail(where, "file name must be <module>.json");
  const Value *perms = v.get("permissions");
  if (!perms || !perms->is_object() || perms->fields().empty()) fail(where + ".permissions", "expected an object");
  for (const auto &kv : perms->fields()) {
    if (kv.first.rfind(m.name + ":", 0) != 0) fail(where + ".permissions." + kv.first, "must start with \"" + m.name + ":\"");
    if (!kv.second.is_string()) fail(where + ".permissions." + kv.first, "expected a description");
    m.permissions.emplace_back(kv.first, kv.second.text());
  }
  const Value *ops = v.get("ops");
  if (!ops || !ops->is_array() || ops->items().empty()) fail(where + ".ops", "expected a non-empty array");
  std::set<std::string> used;
  for (size_t i = 0; i < ops->items().size(); i++) {
    const Value &o = ops->items()[i];
    std::string w = where + ".ops[" + std::to_string(i) + "]";
    if (!o.is_object()) fail(w, "expected an object");
    only_keys(o, w, {"op", "summary", "params", "result", "permission", "scope", "platforms", "blocking", "body", "since",
                     "stability"});
    Op op;
    op.op = str(o, "op", w);
    if (op.op.rfind(m.name + ".", 0) != 0) fail(w + ".op", "must start with \"" + m.name + ".\"");
    op.name = op.op.substr(m.name.size() + 1);
    if (op.name.empty() || !(op.name[0] >= 'a' && op.name[0] <= 'z')) fail(w + ".op", "expected module.verbNoun");
    for (char c : op.name)
      if (!std::isalnum(static_cast<unsigned char>(c))) fail(w + ".op", "expected module.verbNoun");
    for (const auto &other : m.ops)
      if (other.op == op.op) fail(w + ".op", "duplicate");
    op.summary = str(o, "summary", w);
    op.permission = str(o, "permission", w);
    bool declared = false;
    for (const auto &p : m.permissions) declared = declared || p.first == op.permission;
    if (!declared) fail(w + ".permission", "not declared in permissions");
    used.insert(op.permission);
    op.since = str(o, "since", w);
    op.stability = str(o, "stability", w);
    if (op.stability != "experimental" && op.stability != "stable" && op.stability != "deprecated")
      fail(w + ".stability", "expected experimental, stable or deprecated");
    if (!o.get("params")) fail(w + ".params", "required");
    op.params = parse_schema(*o.get("params"), w + ".params", true);
    if (op.params->type != "object") fail(w + ".params", "must be an object schema");
    if (!o.get("result")) fail(w + ".result", "required");
    op.result = parse_schema(*o.get("result"), w + ".result", false, true);
    for (const char *flag : {"blocking", "body"}) {
      const Value *b = o.get(flag);
      if (b && !b->is_bool()) fail(w + "." + flag, "expected a boolean");
      (std::string(flag) == "blocking" ? op.blocking : op.body) = b && b->as_bool();
    }
    const Value *pl = o.get("platforms");
    if (!pl || !pl->is_array() || pl->items().empty()) fail(w + ".platforms", "expected a non-empty array");
    for (const auto &x : pl->items()) {
      static const std::set<std::string> kPl = {"linux", "windows", "macos", "android", "ios"};
      if (!x.is_string() || !kPl.count(x.text())) fail(w + ".platforms", "unknown platform");
      op.platforms.push_back(x.text());
    }
    if (const Value *sc = o.get("scope")) {
      std::string ws = w + ".scope";
      if (!sc->is_object()) fail(ws, "expected an object");
      only_keys(*sc, ws, {"name", "kind", "param", "required"});
      op.scope_name = str(*sc, "name", ws);
      op.scope_kind = str(*sc, "kind", ws);
      op.scope_param = str(*sc, "param", ws);
      if (op.scope_kind != "path" && op.scope_kind != "url" && op.scope_kind != "value")
        fail(ws + ".kind", "expected path, url or value");
      const Schema *ps = nullptr;
      for (const auto &pp : op.params->props)
        if (pp.first == op.scope_param) ps = pp.second.get();
      if (!ps || ps->type != "string") fail(ws + ".param", "must name a string parameter");
      const Value *req = sc->get("required");
      if (req && !req->is_bool()) fail(ws + ".required", "expected a boolean");
      // Paths and URLs need an allow rule unless the definition opts out.
      op.scope_required = req ? req->as_bool() : op.scope_kind != "value";
    }
    m.ops.push_back(std::move(op));
  }
  for (const auto &p : m.permissions)
    if (!used.count(p.first)) fail(where + ".permissions." + p.first, "not used by any operation");
  if (const Value *ev = v.get("events")) {
    if (!ev->is_array()) fail(where + ".events", "expected an array");
    for (size_t i = 0; i < ev->items().size(); i++) {
      const Value &e = ev->items()[i];
      std::string w = where + ".events[" + std::to_string(i) + "]";
      if (!e.is_object()) fail(w, "expected an object");
      only_keys(e, w, {"event", "summary", "payload"});
      Event x;
      x.name = str(e, "event", w);
      if (x.name.rfind(m.name + ".", 0) != 0 || x.name.size() == m.name.size() + 1)
        fail(w + ".event", "must start with \"" + m.name + ".\"");
      for (char c : x.name.substr(m.name.size() + 1))
        if (!std::isalnum(static_cast<unsigned char>(c))) fail(w + ".event", "expected module.name");
      for (const auto &other : m.events)
        if (other.name == x.name) fail(w + ".event", "duplicate");
      x.summary = str(e, "summary", w);
      if (!e.get("payload")) fail(w + ".payload", "required");
      x.payload = parse_schema(*e.get("payload"), w + ".payload", false);
      m.events.push_back(std::move(x));
    }
  }
  return m;
}

// ---- helpers --------------------------------------------------------------------------------

std::string c_string(const std::string &s) {
  std::string o = "\"";
  for (unsigned char c : s) {
    if (c == '"' || c == '\\') {
      o += '\\';
      o += static_cast<char>(c);
    } else if (c < 0x20 || c >= 0x7f) {
      char buf[8];
      std::snprintf(buf, sizeof buf, "\\%03o", c);
      o += buf;
    } else {
      o += static_cast<char>(c);
    }
  }
  return o + "\"";
}

std::string pascal(const std::string &s) {
  std::string o = s;
  if (!o.empty()) o[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(o[0])));
  return o;
}

std::string md_text(const std::string &s) {
  std::string o;
  for (char c : s) {
    if (c == '<') o += "&lt;";
    else if (c == '>') o += "&gt;";
    else if (c == '|') o += "\\|";
    else o += c;
  }
  return o;
}

bool write_file(const fs::path &p, const std::string &content) {
  fs::create_directories(p.parent_path());
  std::ofstream out(p, std::ios::binary);
  out << content;
  return static_cast<bool>(out);
}

// ---- C++ tables -------------------------------------------------------------------------------

struct CppGen {
  std::ostringstream decl;
  int next = 0;

  std::string schema(const Schema &s) {
    std::string items = s.items ? "&" + schema(*s.items) : "nullptr";
    std::string fields = "nullptr";
    if (!s.props.empty()) {
      std::vector<std::string> names;
      for (const auto &p : s.props) names.push_back(schema(*p.second));
      fields = "F" + std::to_string(next++);
      decl << "const Field " << fields << "[] = {";
      for (size_t i = 0; i < s.props.size(); i++)
        decl << (i ? ", " : "") << "{" << c_string(s.props[i].first) << ", &" << names[i] << ", "
             << (s.required.count(s.props[i].first) ? "true" : "false") << "}";
      decl << "};\n";
    }
    std::string enums = "nullptr";
    if (!s.enums.empty()) {
      enums = "E" + std::to_string(next++);
      decl << "const char *const " << enums << "[] = {";
      for (size_t i = 0; i < s.enums.size(); i++) decl << (i ? ", " : "") << c_string(s.enums[i]);
      decl << "};\n";
    }
    std::string name = "S" + std::to_string(next++);
    decl << "const Schema " << name << " = {Type::" << pascal(s.type) << ", "
         << (s.format.empty() ? "nullptr" : c_string(s.format)) << ", " << enums << ", " << s.enums.size() << ", "
         << (s.has_min ? "true" : "false") << ", " << (s.has_max ? "true" : "false") << ", " << s.min << ", " << s.max
         << ", " << s.max_length << ", " << s.max_items << ", " << items << ", " << fields << ", " << s.props.size()
         << ", " << (s.description.empty() ? "nullptr" : c_string(s.description)) << "};\n";
    return name;
  }
};

std::string gen_cpp(const std::vector<Module> &mods) {
  CppGen g;
  std::ostringstream table, perms;
  size_t count = 0, pcount = 0;
  for (const auto &m : mods) {
    for (const auto &p : m.permissions) {
      perms << "    {" << c_string(p.first) << ", " << c_string(m.name) << ", " << c_string(p.second) << "},\n";
      pcount++;
    }
    for (const auto &op : m.ops) {
      std::string ps = g.schema(*op.params), rs = g.schema(*op.result);
      std::string plat;
      for (const auto &p : op.platforms) plat += (plat.empty() ? "k" : " | k") + pascal(p);
      table << "    {" << c_string(op.op) << ", " << c_string(m.name) << ", " << c_string(op.summary) << ", "
            << c_string(op.permission) << ", ";
      if (op.scope_name.empty())
        table << "{}";
      else
        table << "{" << c_string(op.scope_name) << ", " << c_string(op.scope_kind) << ", " << c_string(op.scope_param)
              << ", " << (op.scope_required ? "true" : "false") << "}";
      table << ", &" << ps << ", &" << rs << ", " << plat << ", " << (op.blocking ? "true" : "false") << ", "
            << (op.body ? "true" : "false") << ", " << c_string(op.since) << ", " << c_string(op.stability) << "},\n";
      count++;
    }
  }
  std::ostringstream o;
  o << "// Generated by tureen-opgen from runtime/ops/*.json. Do not edit.\n"
       "// clang-format off\n"
       "#include \"ops.h\"\n\n"
       "namespace tureen::ops {\n"
       "namespace {\n"
    << g.decl.str() << "}  // namespace\n\n"
    << "const OpSpec kOps[] = {\n" << table.str() << "};\n"
    << "const size_t kOpCount = " << count << ";\n\n"
    << "const PermissionSpec kPermissions[] = {\n" << perms.str() << "};\n"
    << "const size_t kPermissionCount = " << pcount << ";\n\n"
    << "}  // namespace tureen::ops\n";
  return o.str();
}

// ---- TypeScript ---------------------------------------------------------------------------------

std::string ts_type(const Schema &s, int indent) {
  if (s.type == "any") return "unknown";
  if (s.type == "bytes") return "Uint8Array";
  if (s.type == "null") return "null";
  if (s.type == "boolean") return "boolean";
  if (s.type == "integer" || s.type == "number") return "number";
  if (s.type == "string") {
    if (s.enums.empty()) return "string";
    std::string o;
    for (size_t i = 0; i < s.enums.size(); i++) o += (i ? " | " : "") + std::string("\"") + s.enums[i] + "\"";
    return o;
  }
  if (s.type == "array") {
    std::string t = s.items ? ts_type(*s.items, indent) : "unknown";
    if (t.find(' ') != std::string::npos && t.front() != '{') t = "(" + t + ")";
    return t + "[]";
  }
  if (s.props.empty()) return "Record<string, never>";
  std::string pad(indent + 2, ' ');
  std::string o = "{\n";
  for (const auto &p : s.props) {
    if (!p.second->description.empty()) o += pad + "/** " + p.second->description + " */\n";
    o += pad + p.first + (s.required.count(p.first) ? "" : "?") + ": " + ts_type(*p.second, indent + 2) + ";\n";
  }
  return o + std::string(indent, ' ') + "}";
}

// Imports only what the module uses, so strict type checks see no unused names.
std::string ts_imports(const Module &m) {
  bool plain = false, binary = false;
  for (const auto &op : m.ops) (op.body || op.result->type == "bytes" ? binary : plain) = true;
  std::string names;
  if (plain) names += "invoke, ";
  if (binary) names += "invokeBinary, ";
  if (!m.events.empty()) names += "listen, ";
  return "import { " + names + "type CallOptions } from \"./core.js\";\n";
}

std::string gen_ts(const Module &m) {
  std::ostringstream o;
  o << "// Generated by tureen-opgen from runtime/ops/" << m.name << ".json. Do not edit.\n"
    << "/**\n * " << m.summary << "\n * @module\n */\n"
    << ts_imports(m);
  for (const auto &op : m.ops) {
    std::string P = pascal(op.name);
    bool has_params = !op.params->props.empty();
    bool all_optional = op.params->required.empty();
    o << "\n";
    if (has_params) o << "export interface " << P << "Params " << ts_type(*op.params, 0) << "\n\n";
    std::string result = ts_type(*op.result, 0);
    if (op.result->type == "object" && !op.result->props.empty()) {
      o << "export interface " << P << "Result " << result << "\n\n";
      result = P + "Result";
    }
    o << "/**\n * " << op.summary << "\n *\n * Permission: `" << op.permission << "`.";
    if (!op.scope_name.empty()) o << " Scope: `" << op.scope_name << "` on `" << op.scope_param << "`.";
    o << "\n * @since " << op.since << " (" << op.stability << ")\n */\n";
    bool bytes = op.result->type == "bytes";
    // Reserved words (store.delete) get a trailing underscore and are
    // exported under their real name, which ES modules allow.
    static const std::set<std::string> reserved = {"delete", "new", "default", "export", "import", "function",
                                                   "class", "return", "switch", "case", "in", "do", "if",
                                                   "for", "while", "var", "let", "const", "void", "with",
                                                   "typeof", "instanceof", "this", "super", "throw", "try",
                                                   "catch", "finally", "yield", "enum", "extends", "null",
                                                   "true", "false", "break", "continue", "debugger", "else"};
    std::string fn = reserved.count(op.name) ? op.name + "_" : op.name;
    if (op.body || bytes) {
      // Byte channel: the body goes in `data`, raw results come back as Uint8Array.
      std::string sig = has_params ? "params: " + P + "Params" : std::string();
      if (op.body) sig += std::string(sig.empty() ? "" : ", ") + "data: ArrayBuffer | ArrayBufferView | Blob";
      else if (has_params && all_optional) sig += " = {}";
      sig += std::string(sig.empty() ? "" : ", ") + "options?: CallOptions";
      std::string opts = op.body ? "{ ...options, body: data" : "{ ...options";
      opts += bytes ? ", binary: true }" : " }";
      o << "export function " << fn << "(" << sig << "): Promise<" << result << "> {\n"
        << "  return invokeBinary(\"" << op.op << "\", " << (has_params ? "params" : "{}") << ", " << opts
        << ") as Promise<" << result << ">;\n}\n";
    } else if (has_params) {
      o << "export function " << fn << "(params: " << P << "Params" << (all_optional ? " = {}" : "")
        << ", options?: CallOptions): Promise<" << result << "> {\n"
        << "  return invoke<" << result << ">(\"" << op.op << "\", params, options);\n}\n";
    } else {
      o << "export function " << fn << "(options?: CallOptions): Promise<" << result << "> {\n"
        << "  return invoke<" << result << ">(\"" << op.op << "\", {}, options);\n}\n";
    }
    if (fn != op.name) o << "export { " << fn << " as " << op.name << " };\n";
  }
  for (const auto &e : m.events) {
    std::string P = pascal(e.name.substr(m.name.size() + 1));
    std::string t = ts_type(*e.payload, 0);
    if (e.payload->type == "object" && !e.payload->props.empty()) {
      o << "\nexport interface " << P << "Event " << t << "\n";
      t = P + "Event";
    }
    o << "\n/**\n * " << e.summary << "\n *\n * Event `" << e.name << "`. Returns a function that removes the listener.\n */\n"
      << "export function on" << P << "(fn: (payload: " << t << ") => void): () => void {\n"
      << "  return listen<" << t << ">(\"" << e.name << "\", fn);\n}\n";
  }
  return o.str();
}

std::string gen_ts_index(const std::vector<Module> &mods) {
  std::ostringstream o;
  o << "// Generated by tureen-opgen. Do not edit.\n"
    << "export * from \"./core.js\";\n";
  for (const auto &m : mods) o << "export * as " << m.name << " from \"./" << m.name << ".js\";\n";
  return o.str();
}

// ---- docs -------------------------------------------------------------------------------------

std::string md_type(const Schema &s) {
  // Table cells hold one line: nested object shapes are named, not expanded.
  if (s.type == "object" && !s.props.empty()) return "object";
  if (s.type == "array" && s.items) return md_type(*s.items) + "[]";
  return ts_type(s, 0);
}

std::string gen_md(const Module &m) {
  std::ostringstream o;
  o << "<!-- Generated by tureen-opgen from runtime/ops/" << m.name << ".json. Do not edit. -->\n"
    << "# `" << m.name << "` module\n\n" << md_text(m.summary) << "\n\nTier: **" << m.tier << "**. Import: `import { "
    << m.name << " } from \"@tureen/api\"`.\n\n## Permissions\n\n| Permission | Grants |\n|---|---|\n";
  for (const auto &p : m.permissions) o << "| `" << p.first << "` | " << md_text(p.second) << " |\n";
  o << "\nGrant them in a capability of `tureen.json`. `" << m.name
    << ":*` grants every permission of the module.\n\n## Operations\n";
  for (const auto &op : m.ops) {
    o << "\n### `" << op.op << "`\n\n" << md_text(op.summary) << "\n\n";
    o << "- Permission: `" << op.permission << "`\n";
    if (!op.scope_name.empty())
      o << "- Scope: `" << op.scope_name << "` (" << op.scope_kind << ") on parameter `" << op.scope_param << "`"
        << (op.scope_required ? ", allow rule required" : ", optional") << "\n";
    std::string plats;
    for (const auto &p : op.platforms) plats += (plats.empty() ? "" : ", ") + p;
    o << "- Platforms: " << plats << "\n- Since " << op.since << ", " << op.stability << "\n";
    if (op.blocking) o << "- Runs on the task pool\n";
    if (op.body) o << "- Takes bytes as the call body\n";
    if (!op.params->props.empty()) {
      o << "\n| Parameter | Type | Required | Description |\n|---|---|---|---|\n";
      for (const auto &p : op.params->props) {
        std::string t = md_type(*p.second);
        if (!p.second->format.empty()) t += " (" + p.second->format + ")";
        if (p.second->has_min || p.second->has_max)
          t += " (" + (p.second->has_min ? std::to_string(p.second->min) : std::string("…")) + "–" +
               (p.second->has_max ? std::to_string(p.second->max) : std::string("…")) + ")";
        if (p.second->max_length) t += " (≤ " + std::to_string(p.second->max_length) + " bytes)";
        o << "| `" << p.first << "` | `" << md_text(t) << "` | " << (op.params->required.count(p.first) ? "yes" : "no")
          << " | " << md_text(p.second->description) << " |\n";
      }
    }
    o << "\nResult:\n\n```ts\n" << ts_type(*op.result, 0) << "\n```\n";
  }
  if (!m.events.empty()) {
    o << "\n## Events\n";
    for (const auto &e : m.events)
      o << "\n### `" << e.name << "`\n\n" << md_text(e.summary) << "\n\nPayload:\n\n```ts\n" << ts_type(*e.payload, 0)
        << "\n```\n";
  }
  return o.str();
}

std::string gen_md_index(const std::vector<Module> &mods) {
  std::ostringstream o;
  o << "<!-- Generated by tureen-opgen from runtime/ops. Do not edit. -->\n"
    << "# API reference\n\n"
    << "Generated from the operation definitions in [`runtime/ops/`](../../runtime/ops/) "
    << "([ADR 0008](../../specs/decisions/0008-operation-definitions.md)). Every operation returns a "
    << "`Promise`, accepts `{ signal, timeoutMs }` and fails with a `TureenError` whose `code` is stable "
    << "([errors](../../specs/core/API_DESIGN.md#errors)). Machine-readable schemas: "
    << "[operations.json](operations.json).\n\n| Module | Tier | Operations | Summary |\n|---|---|---|---|\n";
  for (const auto &m : mods)
    o << "| [`" << m.name << "`](" << m.name << ".md) | " << m.tier << " | " << m.ops.size() << " | "
      << md_text(m.summary) << " |\n";
  return o.str();
}

// ---- JSON Schema ----------------------------------------------------------------------------------

Value json_schema(const Schema &s) {
  Value o = Value::object();
  if (s.type == "bytes") {
    o.set("type", Value::string("string"));
    o.set("contentMediaType", Value::string("application/octet-stream"));
    o.set("description", Value::string("Raw bytes, returned on the byte channel"));
    return o;
  }
  if (s.type != "any") o.set("type", Value::string(s.type));
  if (!s.description.empty()) o.set("description", Value::string(s.description));
  if (!s.format.empty()) o.set("format", Value::string(s.format));
  if (!s.enums.empty()) {
    Value e = Value::array();
    for (const auto &x : s.enums) e.push(Value::string(x));
    o.set("enum", std::move(e));
  }
  if (s.has_min) o.set("minimum", Value::number(s.min));
  if (s.has_max) o.set("maximum", Value::number(s.max));
  if (s.max_length) o.set("maxLength", Value::number(s.max_length));
  if (s.max_items) o.set("maxItems", Value::number(s.max_items));
  if (s.items) o.set("items", json_schema(*s.items));
  if (s.type == "object") {
    Value props = Value::object();
    for (const auto &p : s.props) props.set(p.first, json_schema(*p.second));
    o.set("properties", std::move(props));
    if (!s.required.empty()) {
      Value r = Value::array();
      for (const auto &p : s.props)
        if (s.required.count(p.first)) r.push(Value::string(p.first));
      o.set("required", std::move(r));
    }
    o.set("additionalProperties", Value::boolean(false));
  }
  return o;
}

void pretty(std::string &out, const Value &v, int indent) {
  std::string pad(indent, ' '), pad2(indent + 2, ' ');
  if (v.is_object() && !v.fields().empty()) {
    out += "{\n";
    for (size_t i = 0; i < v.fields().size(); i++) {
      out += pad2;
      tureen::json::write_string(out, v.fields()[i].first);
      out += ": ";
      pretty(out, v.fields()[i].second, indent + 2);
      out += i + 1 < v.fields().size() ? ",\n" : "\n";
    }
    out += pad + "}";
  } else if (v.is_array() && !v.items().empty()) {
    out += "[\n";
    for (size_t i = 0; i < v.items().size(); i++) {
      out += pad2;
      pretty(out, v.items()[i], indent + 2);
      out += i + 1 < v.items().size() ? ",\n" : "\n";
    }
    out += pad + "]";
  } else {
    tureen::json::write(out, v);
  }
}

std::string gen_json(const std::vector<Module> &mods) {
  Value root = Value::object();
  root.set("generatedBy", Value::string("tureen-opgen"));
  Value perms = Value::object(), ops = Value::array();
  for (const auto &m : mods) {
    for (const auto &p : m.permissions) perms.set(p.first, Value::string(p.second));
    for (const auto &op : m.ops) {
      Value o = Value::object();
      o.set("op", Value::string(op.op));
      o.set("module", Value::string(m.name));
      o.set("summary", Value::string(op.summary));
      o.set("permission", Value::string(op.permission));
      if (!op.scope_name.empty()) {
        Value sc = Value::object();
        sc.set("name", Value::string(op.scope_name));
        sc.set("kind", Value::string(op.scope_kind));
        sc.set("param", Value::string(op.scope_param));
        sc.set("required", Value::boolean(op.scope_required));
        o.set("scope", std::move(sc));
      }
      Value pl = Value::array();
      for (const auto &p : op.platforms) pl.push(Value::string(p));
      o.set("platforms", std::move(pl));
      o.set("since", Value::string(op.since));
      o.set("stability", Value::string(op.stability));
      o.set("params", json_schema(*op.params));
      o.set("result", json_schema(*op.result));
      ops.push(std::move(o));
    }
  }
  Value events = Value::array();
  for (const auto &m : mods)
    for (const auto &e : m.events) {
      Value o = Value::object();
      o.set("event", Value::string(e.name));
      o.set("module", Value::string(m.name));
      o.set("summary", Value::string(e.summary));
      o.set("payload", json_schema(*e.payload));
      events.push(std::move(o));
    }
  root.set("permissions", std::move(perms));
  root.set("operations", std::move(ops));
  root.set("events", std::move(events));
  std::string out;
  pretty(out, root, 0);
  return out + "\n";
}

}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) {
    std::fprintf(stderr, "usage: tureen-opgen <repo-root>\n");
    return 2;
  }
  fs::path root = argv[1];
  std::vector<fs::path> files;
  std::error_code ec;
  for (const auto &e : fs::directory_iterator(root / "runtime" / "ops", ec))
    if (e.path().extension() == ".json") files.push_back(e.path());
  if (ec || files.empty()) {
    std::fprintf(stderr, "tureen-opgen: no definitions in runtime/ops\n");
    return 2;
  }
  std::sort(files.begin(), files.end());
  std::vector<Module> mods;
  try {
    std::set<std::string> perms, names;
    for (const auto &f : files) {
      mods.push_back(parse_module(f));
      if (!names.insert(mods.back().name).second) fail(mods.back().file, "duplicate module");
      for (const auto &p : mods.back().permissions)
        if (!perms.insert(p.first).second) fail(mods.back().file, "duplicate permission " + p.first);
    }
  } catch (const Error &e) {
    std::fprintf(stderr, "tureen-opgen: %s\n", e.msg.c_str());
    return 1;
  }
  bool ok = write_file(root / "runtime" / "src" / "generated" / "ops.cpp", gen_cpp(mods));
  for (const auto &m : mods) {
    ok = ok && write_file(root / "sdk" / "api" / "src" / (m.name + ".ts"), gen_ts(m));
    ok = ok && write_file(root / "docs" / "reference" / (m.name + ".md"), gen_md(m));
  }
  ok = ok && write_file(root / "sdk" / "api" / "src" / "index.ts", gen_ts_index(mods));
  ok = ok && write_file(root / "docs" / "reference" / "README.md", gen_md_index(mods));
  ok = ok && write_file(root / "docs" / "reference" / "operations.json", gen_json(mods));
  if (!ok) {
    std::fprintf(stderr, "tureen-opgen: cannot write output\n");
    return 2;
  }
  size_t n = 0;
  for (const auto &m : mods) n += m.ops.size();
  std::printf("tureen-opgen: %zu modules, %zu operations\n", mods.size(), n);
  return 0;
}
