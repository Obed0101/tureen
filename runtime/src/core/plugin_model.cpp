#include "plugin_model.h"

#include <algorithm>
#include <cctype>
#include <deque>
#include <set>
#include <stdexcept>

#include "manifest.h"

namespace tureen::plugin {

namespace {

[[noreturn]] void fail(const std::string &where, const std::string &msg) {
  throw std::runtime_error(where + ": " + msg);
}

bool valid_op_segment(std::string_view s) {
  if (s.empty() || !(s[0] >= 'a' && s[0] <= 'z')) return false;
  for (char c : s)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) return false;
  return true;
}

void only_keys(const json::Value &v, const std::string &where, std::initializer_list<const char *> keys) {
  for (const auto &kv : v.fields()) {
    bool ok = false;
    for (const char *k : keys) ok = ok || kv.first == k;
    if (!ok) fail(where + "." + kv.first, "unknown key");
  }
}

const std::string &nonempty_str(const json::Value &v, const char *key, const std::string &where, bool required = true) {
  static const std::string empty;
  const json::Value *x = v.get(key);
  if (!x) {
    if (required) fail(where + "." + key, "required");
    return empty;
  }
  if (!x->is_string() || x->text().empty()) fail(where + "." + key, "expected a non-empty string");
  return x->text();
}

bool get_bool(const json::Value &v, const char *key, const std::string &where, bool def) {
  const json::Value *x = v.get(key);
  if (!x) return def;
  if (!x->is_bool()) fail(where + "." + key, "expected true or false");
  return x->as_bool();
}

std::optional<int64_t> get_int(const json::Value &v, const char *key, const std::string &where) {
  const json::Value *x = v.get(key);
  if (!x) return std::nullopt;
  auto n = x->is_number() ? x->as_int() : std::nullopt;
  if (!n) fail(where + "." + key, "expected an integer");
  return n;
}

std::shared_ptr<Schema> parse_schema(const json::Value &v, const std::string &where, bool allow_bytes,
                                     bool allow_stream_type, bool stream_props) {
  if (!v.is_object()) fail(where, "expected a schema object");
  only_keys(v, where, {"type", "format", "description", "enum", "minimum", "maximum", "maxLength", "maxItems",
                       "items", "properties", "additionalProperties", "maxProperties", "required", "nullable"});
  auto s = std::make_shared<Schema>();
  s->type = v.get("type") ? nonempty_str(v, "type", where) : "any";
  static const std::set<std::string> kTypes = {"any", "null", "boolean", "integer", "number", "string", "object", "array"};
  if (!kTypes.count(s->type) && !(allow_bytes && s->type == "bytes") && !(allow_stream_type && s->type == "stream"))
    fail(where + ".type", "unknown type \"" + s->type + "\"");
  if (s->type == "stream") {
    for (const auto &f : v.fields())
      if (f.first != "type" && f.first != "description")
        fail(where + "." + f.first, "not allowed on a stream property");
    if (s->nullable) fail(where + ".nullable", "stream properties cannot be nullable");
  }
  s->description = nonempty_str(v, "description", where, false);
  s->format = nonempty_str(v, "format", where, false);
  if (!s->format.empty()) {
    static const std::set<std::string> kFormats = {"tureen-path", "url", "app-url", "window-label", "event-name",
                                                   "color"};
    if (s->type != "string" || !kFormats.count(s->format)) fail(where + ".format", "unknown format or not a string");
  }
  s->nullable = get_bool(v, "nullable", where, false);
  if (s->nullable && (s->type == "null" || s->type == "any"))
    fail(where + ".nullable", "the type already accepts null");
  if (const json::Value *e = v.get("enum")) {
    if (s->type != "string" || !e->is_array() || e->items().empty()) fail(where + ".enum", "expected string values");
    for (const auto &x : e->items()) {
      if (!x.is_string()) fail(where + ".enum", "expected strings");
      s->enums.push_back(x.text());
    }
  }
  if (auto n = get_int(v, "minimum", where)) {
    if (s->type != "integer") fail(where + ".minimum", "only for integers");
    s->has_minimum = true;
    s->minimum = *n;
  }
  if (auto n = get_int(v, "maximum", where)) {
    if (s->type != "integer") fail(where + ".maximum", "only for integers");
    s->has_maximum = true;
    s->maximum = *n;
  }
  if (s->has_minimum && s->has_maximum && s->minimum > s->maximum)
    fail(where + ".minimum", "greater than maximum");
  auto uint_key = [&](const char *key, uint32_t &out) {
    if (auto n = get_int(v, key, where)) {
      if (*n < 0 || *n > 0xffffffffLL) fail(where + "." + key, "expected a non-negative integer");
      out = static_cast<uint32_t>(*n);
    }
  };
  uint_key("maxLength", s->max_length);
  uint_key("maxItems", s->max_items);
  uint_key("maxProperties", s->max_properties);
  if (s->max_length && s->type != "string") fail(where + ".maxLength", "only for strings");
  if (s->max_items && s->type != "array") fail(where + ".maxItems", "only for arrays");
  if (s->max_properties && s->type != "object") fail(where + ".maxProperties", "only for objects");
  if (const json::Value *it = v.get("items")) {
    if (s->type != "array") fail(where + ".items", "only for arrays");
    s->items = parse_schema(*it, where + ".items", false, false, false);
  }
  if (const json::Value *ap = v.get("additionalProperties")) {
    if (s->type != "object") fail(where + ".additionalProperties", "only for objects");
    s->additional = parse_schema(*ap, where + ".additionalProperties", false, false, false);
  }
  std::set<std::string> required;
  if (const json::Value *r = v.get("required")) {
    if (s->type != "object" || !r->is_array()) fail(where + ".required", "only for objects and an array");
    for (const auto &x : r->items()) {
      if (!x.is_string() || !required.insert(x.text()).second) fail(where + ".required", "expected unique strings");
    }
  }
  if (const json::Value *p = v.get("properties")) {
    if (s->type != "object" || !p->is_object()) fail(where + ".properties", "expected an object");
    bool has_stream = false;
    for (const auto &kv : p->fields()) {
      Schema::Property prop;
      prop.name = kv.first;
      prop.schema = parse_schema(kv.second, where + ".properties." + kv.first, false, stream_props, false);
      prop.required = required.count(kv.first) != 0;
      if (prop.schema->type == "stream") {
        has_stream = true;
        if (!stream_props) fail(where + ".properties." + kv.first, "stream properties are only allowed at the top level of params or result");
        if (!prop.required) fail(where + ".properties." + kv.first, "stream properties must be required");
      }
      s->properties.push_back(std::move(prop));
    }
    if (has_stream && s->additional) fail(where + ".additionalProperties", "stream properties cannot be combined with additionalProperties");
    for (const auto &r : required) {
      bool found = false;
      for (const auto &prop : s->properties) found = found || prop.name == r;
      if (!found) fail(where + ".required", "unknown property \"" + r + "\"");
    }
  }
  if (s->type == "stream" && !s->description.empty()) {
    // Description is allowed; no other constraints.
  }
  return s;
}

uint32_t platform_mask_for(const std::vector<std::string> &p) {
  uint32_t m = 0;
  for (const auto &x : p) {
    if (x == "linux") m |= ops::kLinux;
    else if (x == "windows") m |= ops::kWindows;
    else if (x == "macos") m |= ops::kMacos;
    else if (x == "android") m |= ops::kAndroid;
    else if (x == "ios") m |= ops::kIos;
  }
  return m;
}

std::vector<std::string> collect_streams(const std::shared_ptr<Schema> &root) {
  std::vector<std::string> out;
  if (!root || root->type != "object") return out;
  for (const auto &p : root->properties)
    if (p.schema && p.schema->type == "stream") out.push_back(p.name);
  return out;
}

}  // namespace

bool valid_version(std::string_view v) {
  if (v.empty() || v.size() > 64) return false;
  int dots = 0;
  bool digit = false;
  for (char c : v) {
    if (c == '.') {
      if (!digit) return false;
      if (++dots > 2) return false;
      digit = false;
    } else if (c >= '0' && c <= '9') {
      digit = true;
    } else {
      return false;
    }
  }
  return digit;
}

bool valid_target_name(std::string_view t) {
  if (t.empty() || t.size() > 64) return false;
  size_t dash = t.find('-');
  if (dash == std::string_view::npos || dash == 0 || dash + 1 == t.size()) return false;
  for (char c : t)
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) return false;
  return true;
}

bool valid_package_path(std::string_view p) {
  if (p.empty() || p.size() > 512 || p[0] == '/' || p[0] == '\\' || (p.size() > 1 && p[1] == ':')) return false;
  size_t start = 0;
  while (start <= p.size()) {
    size_t end = p.find('/', start);
    if (end == std::string_view::npos) end = p.size();
    std::string_view seg = p.substr(start, end - start);
    if (seg.empty() || seg == "." || seg == "..") return false;
    for (char c : seg)
      if (static_cast<unsigned char>(c) < 0x20 || c == '\\' || c == ':') return false;
    start = end + 1;
  }
  return true;
}

int compare_versions(std::string_view a, std::string_view b) {
  auto next = [](std::string_view s, size_t &pos) -> int64_t {
    size_t end = s.find('.', pos);
    if (end == std::string_view::npos) end = s.size();
    int64_t n = 0;
    for (size_t i = pos; i < end; i++) {
      if (s[i] < '0' || s[i] > '9') return 0;
      n = n * 10 + (s[i] - '0');
    }
    pos = end + 1;
    return n;
  };
  size_t pa = 0, pb = 0;
  for (int i = 0; i < 3; i++) {
    int64_t x = pa < a.size() ? next(a, pa) : 0;
    int64_t y = pb < b.size() ? next(b, pb) : 0;
    if (x != y) return x < y ? -1 : 1;
  }
  return 0;
}

std::optional<Manifest> parse_manifest(std::string_view text, std::string &error) {
  json::Limits lim;
  lim.max_bytes = 1u << 20;
  lim.max_depth = 32;
  auto pr = json::parse(text, lim);
  if (!pr.ok()) {
    error = pr.error == json::ParseError::DuplicateKey ? "duplicate key" : "not valid JSON";
    return std::nullopt;
  }
  try {
    const json::Value &v = pr.value;
    if (!v.is_object()) fail("tureen-plugin.json", "expected an object");
    only_keys(v, "tureen-plugin.json",
              {"name", "version", "kind", "abi", "minRuntime", "ops", "permissions", "targets", "license", "sbom"});
    Manifest m;
    m.name = nonempty_str(v, "name", "tureen-plugin.json");
    if (!valid_plugin_name(m.name)) fail("name", "expected a lowercase plugin name that is not a core module");
    m.version = nonempty_str(v, "version", "tureen-plugin.json");
    if (!valid_version(m.version)) fail("version", "expected a semantic version such as 1.2.0");
    m.kind = nonempty_str(v, "kind", "tureen-plugin.json");
    if (m.kind != "sidecar") fail("kind", "only \"sidecar\" plugins are implemented in this version");
    auto abi = get_int(v, "abi", "tureen-plugin.json");
    if (!abi || *abi < 1 || *abi > 1000) fail("abi", "required positive integer (sidecar protocol ABI)");
    m.abi = static_cast<int>(*abi);
    m.min_runtime = nonempty_str(v, "minRuntime", "tureen-plugin.json");
    if (!valid_version(m.min_runtime)) fail("minRuntime", "expected a semantic version such as 1.0.0");
    m.ops_path = nonempty_str(v, "ops", "tureen-plugin.json");
    if (m.ops_path != "ops/" + m.name + ".json") fail("ops", "expected \"ops/" + m.name + ".json\"");
    const json::Value *perms = v.get("permissions");
    if (!perms || !perms->is_array() || perms->items().empty()) fail("permissions", "expected a non-empty array");
    for (const auto &p : perms->items()) {
      if (!p.is_string() || p.text().size() > 128 || p.text().rfind(m.name + ":", 0) != 0)
        fail("permissions", "each entry must be a string starting with \"" + m.name + ":\"");
      if (std::find(m.permissions.begin(), m.permissions.end(), p.text()) != m.permissions.end())
        fail("permissions", "duplicate \"" + p.text() + "\"");
      m.permissions.push_back(p.text());
    }
    const json::Value *targets = v.get("targets");
    if (!targets || !targets->is_object() || targets->fields().empty()) fail("targets", "expected a non-empty object");
    for (const auto &kv : targets->fields()) {
      if (!valid_target_name(kv.first)) fail("targets." + kv.first, "unknown target name");
      if (!kv.second.is_string() || !valid_package_path(kv.second.text()))
        fail("targets." + kv.first, "expected a package-relative file path");
      if (kv.first.compare(0, 7, "windows") == 0 && kv.second.text().size() >= 4 &&
          kv.second.text().compare(kv.second.text().size() - 4, 4, ".exe") != 0)
        fail("targets." + kv.first, "Windows target binary must end in .exe");
      m.targets[kv.first] = kv.second.text();
    }
    m.license = nonempty_str(v, "license", "tureen-plugin.json", false);
    m.sbom = nonempty_str(v, "sbom", "tureen-plugin.json", false);
    if (!m.sbom.empty() && !valid_package_path(m.sbom)) fail("sbom", "expected a package-relative path");
    return m;
  } catch (const std::exception &e) {
    error = e.what();
    return std::nullopt;
  }
}

std::optional<OpsFile> parse_ops(std::string_view text, const std::string &expected_module, std::string &error) {
  json::Limits lim;
  lim.max_bytes = 2u << 20;
  lim.max_depth = 64;
  auto pr = json::parse(text, lim);
  if (!pr.ok()) {
    error = pr.error == json::ParseError::DuplicateKey ? "duplicate key" : "not valid JSON";
    return std::nullopt;
  }
  try {
    const json::Value &v = pr.value;
    if (!v.is_object()) fail("ops file", "expected an object");
    only_keys(v, "ops file", {"module", "summary", "tier", "permissions", "ops", "events"});
    OpsFile m;
    m.module = nonempty_str(v, "module", "ops file");
    if (m.module != expected_module) fail("module", "must equal plugin name \"" + expected_module + "\"");
    if (!valid_plugin_name(m.module)) fail("module", "invalid plugin module name");
    m.summary = nonempty_str(v, "summary", "ops file");
    m.tier = nonempty_str(v, "tier", "ops file");
    if (m.tier != "plugin") fail("tier", "expected \"plugin\"");
    const json::Value *perms = v.get("permissions");
    if (!perms || !perms->is_object() || perms->fields().empty()) fail("ops file.permissions", "expected an object");
    std::set<std::string> used_perms, seen_perms;
    for (const auto &kv : perms->fields()) {
      if (kv.first.rfind(m.module + ":", 0) != 0) fail("ops file.permissions." + kv.first, "must start with \"" + m.module + ":\"");
      if (!kv.second.is_string() || kv.second.text().empty()) fail("ops file.permissions." + kv.first, "expected a description");
      if (!seen_perms.insert(kv.first).second) fail("ops file.permissions." + kv.first, "duplicate");
      m.permissions.emplace_back(kv.first, kv.second.text());
    }
    const json::Value *ops_v = v.get("ops");
    if (!ops_v || !ops_v->is_array() || ops_v->items().empty()) fail("ops file.ops", "expected a non-empty array");
    if (ops_v->items().size() > 256) fail("ops file.ops", "more than 256 operations");
    std::set<std::string> seen_ops;
    for (size_t i = 0; i < ops_v->items().size(); i++) {
      const json::Value &o = ops_v->items()[i];
      std::string w = "ops[" + std::to_string(i) + "]";
      if (!o.is_object()) fail(w, "expected an object");
      only_keys(o, w, {"op", "summary", "params", "result", "permission", "scope", "platforms", "blocking", "body", "since",
                       "stability", "streamChunkBytes", "streamWindow", "timeoutMs"});
      Op op;
      op.op = nonempty_str(o, "op", w);
      if (op.op.rfind(m.module + ".", 0) != 0) fail(w + ".op", "must start with \"" + m.module + ".\"");
      op.name = op.op.substr(m.module.size() + 1);
      if (!valid_op_segment(op.name)) fail(w + ".op", "expected module.verbNoun");
      if (!seen_ops.insert(op.op).second) fail(w + ".op", "duplicate");
      op.summary = nonempty_str(o, "summary", w);
      op.permission = nonempty_str(o, "permission", w);
      bool declared = false;
      for (const auto &p : m.permissions) declared = declared || p.first == op.permission;
      if (!declared) fail(w + ".permission", "not declared in permissions");
      used_perms.insert(op.permission);
      op.since = nonempty_str(o, "since", w);
      if (!valid_version(op.since)) fail(w + ".since", "expected a version");
      op.stability = nonempty_str(o, "stability", w);
      if (op.stability != "experimental" && op.stability != "stable" && op.stability != "deprecated")
        fail(w + ".stability", "expected experimental, stable or deprecated");
      if (!o.get("params")) fail(w + ".params", "required");
      op.params = parse_schema(*o.get("params"), w + ".params", false, false, true);
      if (op.params->type != "object") fail(w + ".params", "must be an object schema");
      if (!o.get("result")) fail(w + ".result", "required");
      op.result = parse_schema(*o.get("result"), w + ".result", true, false, true);
      if (op.result->type == "stream") fail(w + ".result", "declare stream result fields as object properties");
      op.blocking = get_bool(o, "blocking", w, false);
      op.body = get_bool(o, "body", w, false);
      if (auto n = get_int(o, "streamChunkBytes", w)) {
        if (*n < 4096 || *n > 1048576) fail(w + ".streamChunkBytes", "expected 4096..1048576");
        op.stream_chunk_bytes = static_cast<uint32_t>(*n);
      }
      if (auto n = get_int(o, "streamWindow", w)) {
        if (*n < 1 || *n > 16) fail(w + ".streamWindow", "expected 1..16");
        op.stream_window = static_cast<uint32_t>(*n);
      }
      if (op.stream_chunk_bytes * op.stream_window > (16u << 20))
        fail(w, "streamWindow * streamChunkBytes exceeds 16 MiB per stream");
      if (auto n = get_int(o, "timeoutMs", w)) {
        if (*n < 0 || *n > 3600000) fail(w + ".timeoutMs", "expected 0..3600000");
        op.has_timeout = true;
        op.timeout_ms = static_cast<uint32_t>(*n);
      }
      const json::Value *pl = o.get("platforms");
      if (!pl || !pl->is_array() || pl->items().empty()) fail(w + ".platforms", "expected a non-empty array");
      std::set<std::string> seen_platforms;
      for (const auto &x : pl->items()) {
        static const std::set<std::string> kPl = {"linux", "windows", "macos", "android", "ios"};
        if (!x.is_string() || !kPl.count(x.text())) fail(w + ".platforms", "unknown platform");
        if (!seen_platforms.insert(x.text()).second) fail(w + ".platforms", "duplicate platform");
        op.platforms.push_back(x.text());
      }
      op.platform_mask = platform_mask_for(op.platforms);
      if (const json::Value *sc = o.get("scope")) {
        std::string ws = w + ".scope";
        if (!sc->is_object()) fail(ws, "expected an object");
        only_keys(*sc, ws, {"name", "kind", "param", "required", "acceptsUserGrants"});
        op.scope.present = true;
        op.scope.name = nonempty_str(*sc, "name", ws);
        if (op.scope.name != m.module && op.scope.name.rfind(m.module + ".", 0) != 0)
          fail(ws + ".name", "must be \"" + m.module + "\" or start with \"" + m.module + ".\"");
        op.scope.kind = nonempty_str(*sc, "kind", ws);
        if (op.scope.kind != "path" && op.scope.kind != "url" && op.scope.kind != "value")
          fail(ws + ".kind", "expected path, url or value");
        op.scope.param = nonempty_str(*sc, "param", ws);
        const Schema *ps = nullptr;
        for (const auto &pp : op.params->properties)
          if (pp.name == op.scope.param) ps = pp.schema.get();
        if (!ps || ps->type != "string") fail(ws + ".param", "must name a string parameter");
        if (const json::Value *req = sc->get("required")) {
          if (!req->is_bool()) fail(ws + ".required", "expected true or false");
          op.scope.required = req->as_bool();
        } else {
          op.scope.required = op.scope.kind != "value";
        }
        if (const json::Value *grants = sc->get("acceptsUserGrants")) {
          if (op.scope.kind != "path") fail(ws + ".acceptsUserGrants", "only valid on path scopes");
          if (!grants->is_array() || grants->items().empty() || grants->items().size() > 2)
            fail(ws + ".acceptsUserGrants", "expected a non-empty array of fs:read and/or fs:write");
          uint8_t flags = 0;
          for (const auto &g : grants->items()) {
            if (!g.is_string()) fail(ws + ".acceptsUserGrants", "expected strings");
            if (g.text() == "fs:read") {
              if (flags & ops::kGrantFsRead) fail(ws + ".acceptsUserGrants", "duplicate fs:read");
              flags |= ops::kGrantFsRead;
            } else if (g.text() == "fs:write") {
              if (flags & ops::kGrantFsWrite) fail(ws + ".acceptsUserGrants", "duplicate fs:write");
              flags |= ops::kGrantFsWrite;
            } else {
              fail(ws + ".acceptsUserGrants", "expected fs:read or fs:write");
            }
          }
          op.scope.grant_flags = flags;
        }
        if (op.scope.present && op.scope.name == m.module && op.scope.kind != "value" && op.scope.grant_flags == 0) {
          // Static plugin scope rules still work; no special check needed.
        }
      }
      op.input_streams = collect_streams(op.params);
      op.output_streams = collect_streams(op.result);
      op.returns_bytes = op.result->type == "bytes";
      if (op.input_streams.size() + op.output_streams.size() > 8)
        fail(w, "at most 8 stream ports per operation");
      if (op.body && !op.input_streams.empty()) fail(w, "body: true cannot be combined with input stream properties");
      if (op.returns_bytes && !op.output_streams.empty())
        fail(w, "whole-result bytes cannot be combined with output stream properties");
      if (op.result->type == "object" && !op.output_streams.empty()) {
        // Result object with output stream ports: sidecar result value holds
        // only JSON fields; stream ids are attached by the host.
      }
      m.ops.push_back(std::move(op));
    }
    for (const auto &p : m.permissions)
      if (!used_perms.count(p.first)) fail("ops file.permissions." + p.first, "not used by any operation");
    if (const json::Value *ev = v.get("events")) {
      if (!ev->is_array()) fail("ops file.events", "expected an array");
      std::set<std::string> seen_events;
      for (size_t i = 0; i < ev->items().size(); i++) {
        const json::Value &e = ev->items()[i];
        std::string w = "events[" + std::to_string(i) + "]";
        if (!e.is_object()) fail(w, "expected an object");
        only_keys(e, w, {"event", "summary", "payload", "lossless"});
        Event x;
        x.event = nonempty_str(e, "event", w);
        if (x.event.rfind(m.module + ".", 0) != 0 || x.event.size() <= m.module.size() + 1)
          fail(w + ".event", "must start with \"" + m.module + ".\"");
        for (char c : x.event)
          if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' ||
                c == '_' || c == ':'))
            fail(w + ".event", "invalid event name");
        if (!seen_events.insert(x.event).second) fail(w + ".event", "duplicate");
        x.summary = nonempty_str(e, "summary", w);
        x.lossless = get_bool(e, "lossless", w, false);
        if (!e.get("payload")) fail(w + ".payload", "required");
        x.payload = parse_schema(*e.get("payload"), w + ".payload", false, false, false);
        m.events.push_back(std::move(x));
      }
    }
    return m;
  } catch (const std::exception &e) {
    error = e.what();
    return std::nullopt;
  }
}

bool validate_package(const Manifest &m, const OpsFile &f, std::string &error) {
  if (m.name != f.module) {
    error = "plugin module \"" + f.module + "\" does not match package name \"" + m.name + "\"";
    return false;
  }
  std::set<std::string> declared, manifest_perms;
  for (const auto &p : f.permissions) declared.insert(p.first);
  for (const auto &p : m.permissions) manifest_perms.insert(p);
  if (declared != manifest_perms) {
    error = "tureen-plugin.json permissions must equal the permissions declared in " + m.ops_path;
    return false;
  }
  for (const auto &p : f.permissions) {
    if (ops::find_permission(p.first)) {
      error = "permission \"" + p.first + "\" collides with a core permission";
      return false;
    }
  }
  for (const auto &op : f.ops) {
    if (ops::find(op.op)) {
      error = "operation \"" + op.op + "\" collides with a core operation";
      return false;
    }
    if (op.op.size() > 128) {
      error = "operation \"" + op.op + "\" is longer than 128 bytes";
      return false;
    }
  }
  return true;
}

bool validate_m1_features(const OpsFile &f, std::string &error, bool allow_input_streams) {
  if (allow_input_streams) return true;
  for (const auto &op : f.ops) {
    if (!op.input_streams.empty()) {
      error = "operation \"" + op.op + "\": JS-to-native input stream ports are not implemented yet";
      return false;
    }
  }
  return true;
}

// ---- compiled dynamic table -------------------------------------------------------

struct CompiledOps::Impl {
  std::deque<std::string> strings;
  std::vector<std::unique_ptr<ops::Schema>> schemas;
  std::vector<std::unique_ptr<ops::Field[]>> fields;
  std::vector<std::unique_ptr<const char *[]>> enums;
  std::map<std::string, std::pair<const ops::Schema *, bool>> events;  // name -> schema, lossless

  const char *keep(const std::string &s) {
    strings.push_back(s);
    return strings.back().c_str();
  }

  const ops::Schema *convert(const Schema &s, bool drop_streams) {
    auto out = std::make_unique<ops::Schema>();
    if (s.type == "any") out->type = ops::Type::Any;
    else if (s.type == "null") out->type = ops::Type::Null;
    else if (s.type == "boolean") out->type = ops::Type::Boolean;
    else if (s.type == "integer") out->type = ops::Type::Integer;
    else if (s.type == "number") out->type = ops::Type::Number;
    else if (s.type == "string") out->type = ops::Type::String;
    else if (s.type == "bytes") out->type = ops::Type::Bytes;
    else if (s.type == "stream") out->type = ops::Type::Stream;
    else if (s.type == "object") out->type = ops::Type::Object;
    else if (s.type == "array") out->type = ops::Type::Array;
    else out->type = ops::Type::Any;
    if (!s.format.empty()) out->format = keep(s.format);
    if (!s.description.empty()) out->description = keep(s.description);
    out->nullable = s.nullable;
    out->has_minimum = s.has_minimum;
    out->has_maximum = s.has_maximum;
    out->minimum = s.minimum;
    out->maximum = s.maximum;
    out->max_length = s.max_length;
    out->max_items = s.max_items;
    out->max_properties = s.max_properties;
    if (!s.enums.empty()) {
      auto arr = std::make_unique<const char *[]>(s.enums.size());
      for (size_t i = 0; i < s.enums.size(); i++) arr[i] = keep(s.enums[i]);
      out->enum_values = arr.get();
      out->enum_count = s.enums.size();
      enums.push_back(std::move(arr));
    }
    if (s.items) out->items = convert(*s.items, drop_streams);
    if (s.additional) out->additional = convert(*s.additional, drop_streams);
    if (!s.properties.empty()) {
      std::vector<ops::Field> temp;
      for (const auto &p : s.properties) {
        if (drop_streams && p.schema && p.schema->type == "stream") continue;
        temp.push_back({keep(p.name), convert(*p.schema, drop_streams), p.required});
      }
      if (!temp.empty()) {
        auto arr = std::make_unique<ops::Field[]>(temp.size());
        for (size_t i = 0; i < temp.size(); i++) arr[i] = temp[i];
        out->fields = arr.get();
        out->field_count = temp.size();
        fields.push_back(std::move(arr));
      }
    }
    const ops::Schema *ptr = out.get();
    schemas.push_back(std::move(out));
    return ptr;
  }
};

CompiledOps::CompiledOps() : impl_(std::make_unique<Impl>()) {}
CompiledOps::~CompiledOps() = default;
CompiledOps::CompiledOps(CompiledOps &&) noexcept = default;
CompiledOps &CompiledOps::operator=(CompiledOps &&) noexcept = default;

bool CompiledOps::Entry::validate_params(const json::Value &args, std::string &error) const {
  if (auto e = ops::validate(*params_json_schema, args, "params")) {
    error = *e;
    return false;
  }
  for (const auto &port : model.input_streams) {
    if (args.get(port)) {
      error = "params." + port + ": stream parameters cannot be sent as JSON";
      return false;
    }
  }
  return true;
}

bool CompiledOps::Entry::validate_result_json(const json::Value &value, std::string &error) const {
  if (model.returns_bytes) {
    if (!value.is_null()) {
      error = "result: bytes operations return no value object";
      return false;
    }
    return true;
  }
  if (auto e = ops::validate(*result_json_schema, value, "result")) {
    error = *e;
    return false;
  }
  for (const auto &port : model.output_streams) {
    if (value.is_object() && value.get(port)) {
      error = "result." + port + ": stream result fields are not JSON values";
      return false;
    }
  }
  return true;
}

bool CompiledOps::build(const std::string &plugin_name, const OpsFile &file, std::string &error) {
  if (file.module != plugin_name) {
    error = "ops module does not match plugin name";
    return false;
  }
  entries_.clear();
  input_streams_ = false;
  impl_->strings.clear();
  impl_->schemas.clear();
  impl_->fields.clear();
  impl_->enums.clear();
  impl_->events.clear();
  for (const auto &ev : file.events) {
    const ops::Schema *es = impl_->convert(*ev.payload, false);
    impl_->events[ev.event] = {es, ev.lossless};
  }
  for (const auto &op : file.ops) {
    auto e = std::make_unique<Entry>();
    e->name = op.op;
    e->model = op;
    e->module = impl_->keep(op.op.substr(0, op.op.find('.')));
    e->summary = op.summary;
    e->permission = op.permission;
    e->since = op.since;
    e->stability = op.stability;
    e->scope_name = op.scope.name;
    e->scope_kind = op.scope.kind;
    e->scope_param = op.scope.param;
    e->spec.op = impl_->keep(op.op);
    e->spec.module = impl_->keep(e->module);
    e->spec.summary = impl_->keep(e->summary);
    e->spec.permission = impl_->keep(e->permission);
    e->spec.since = impl_->keep(e->since);
    e->spec.stability = impl_->keep(e->stability);
    if (op.scope.present) {
      e->spec.scope.name = impl_->keep(e->scope_name);
      e->spec.scope.kind = impl_->keep(e->scope_kind);
      e->spec.scope.param = impl_->keep(e->scope_param);
      e->spec.scope.required = op.scope.required;
      e->spec.scope.grant_flags = op.scope.grant_flags;
    }
    e->params_json_schema = impl_->convert(*op.params, true);
    e->result_json_schema = impl_->convert(*op.result, true);
    e->spec.params = e->params_json_schema;
    e->spec.result = e->result_json_schema;
    e->spec.platforms = op.platform_mask;
    e->spec.blocking = op.blocking;
    e->spec.body = op.body;
    if (!op.input_streams.empty()) input_streams_ = true;
    // Keep strings referenced by spec/schema alive in impl_->strings; copy
    // summary/since fields used by Entry point into stable storage above.
    entries_[op.op] = std::move(e);
  }
  return true;
}

const CompiledOps::Entry *CompiledOps::find(std::string_view op) const {
  auto it = entries_.find(std::string(op));
  return it == entries_.end() ? nullptr : it->second.get();
}

bool CompiledOps::has_event(std::string_view name) const {
  return impl_ && impl_->events.count(std::string(name)) != 0;
}

bool CompiledOps::event_lossless(std::string_view name) const {
  if (!impl_) return false;
  auto it = impl_->events.find(std::string(name));
  return it != impl_->events.end() && it->second.second;
}

bool CompiledOps::validate_event(std::string_view name, const json::Value &payload, std::string &error) const {
  if (!impl_) return false;
  auto it = impl_->events.find(std::string(name));
  if (it == impl_->events.end()) {
    error = "undeclared event \"" + std::string(name) + "\"";
    return false;
  }
  if (auto e = ops::validate(*it->second.first, payload, "payload")) {
    error = *e;
    return false;
  }
  return true;
}

std::vector<std::string> CompiledOps::events() const {
  std::vector<std::string> out;
  if (impl_)
    for (const auto &kv : impl_->events) out.push_back(kv.first);
  return out;
}

json::Value schema_to_json(const Schema &s) {
  json::Value o = json::Value::object();
  if (s.type != "any") o.set("type", json::Value::string(s.type));
  if (!s.format.empty()) o.set("format", json::Value::string(s.format));
  if (!s.description.empty()) o.set("description", json::Value::string(s.description));
  if (s.nullable) o.set("nullable", json::Value::boolean(true));
  if (!s.enums.empty()) {
    json::Value e = json::Value::array();
    for (const auto &x : s.enums) e.push(json::Value::string(x));
    o.set("enum", std::move(e));
  }
  if (s.has_minimum) o.set("minimum", json::Value::number(s.minimum));
  if (s.has_maximum) o.set("maximum", json::Value::number(s.maximum));
  if (s.max_length) o.set("maxLength", json::Value::number(static_cast<int64_t>(s.max_length)));
  if (s.max_items) o.set("maxItems", json::Value::number(static_cast<int64_t>(s.max_items)));
  if (s.max_properties) o.set("maxProperties", json::Value::number(static_cast<int64_t>(s.max_properties)));
  if (s.items) o.set("items", schema_to_json(*s.items));
  if (s.additional) o.set("additionalProperties", schema_to_json(*s.additional));
  if (!s.properties.empty()) {
    json::Value p = json::Value::object();
    json::Value req = json::Value::array();
    for (const auto &prop : s.properties) {
      if (!prop.schema) continue;
      if (prop.schema->type == "stream") continue;  // params stream ports are not JSON
      p.set(prop.name, schema_to_json(*prop.schema));
      if (prop.required) req.push(json::Value::string(prop.name));
    }
    o.set("properties", std::move(p));
    if (!req.items().empty()) o.set("required", std::move(req));
  }
  return o;
}

}  // namespace tureen::plugin
