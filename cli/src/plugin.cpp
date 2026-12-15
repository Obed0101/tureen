#include "plugin.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <sstream>

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

#include "ops.h"
#include "store.h"
#include "ui.h"

namespace tureen::cli {

using json::Value;
namespace fs = std::filesystem;

namespace {

bool is_inside(const std::string &root, const std::string &path) {
#if defined(_WIN32)
  auto fold = [](char c) {
    if (c == '/') c = '\\';
    return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  };
  if (path.size() < root.size()) return false;
  for (size_t i = 0; i < root.size(); i++)
    if (fold(path[i]) != fold(root[i])) return false;
  if (path.size() == root.size()) return true;
  char next = path[root.size()];
  return next == '/' || next == '\\';
#else
  if (path == root) return true;
  if (path.size() <= root.size() || path.compare(0, root.size(), root) != 0) return false;
  char next = path[root.size()];
  return next == '/' || next == '\\';
#endif
}

std::optional<std::string> canonical_inside(const std::string &root, const std::string &path) {
  auto r = real_path(path);
  if (!r) return std::nullopt;
  if (!is_inside(root, *r)) return std::nullopt;
  return *r;
}

bool read_regular(const std::string &path, size_t max, std::string &out, std::string &error) {
  if (!is_file(path)) {
    error = "missing file";
    return false;
  }
  auto t = read_file(path, max);
  if (!t) {
    error = "cannot read or file is too large";
    return false;
  }
  out = std::move(*t);
  return true;
}

bool hash_bytes(const std::string &bytes, uint64_t &size, std::string &hash) {
  size = bytes.size();
  hash = store::blake3_hex(bytes);
  return true;
}

bool resolve_package(const std::string &project_canon, const PluginSpec &spec, ResolvedPlugin &out,
                     std::string &error) {
  out = ResolvedPlugin{};
  out.spec = spec;
  std::string dir;
  if (!is_dir(join_path(project_canon, spec.path))) {
    error = "plugin \"" + spec.name + "\": path \"" + spec.path + "\" is not a directory";
    return false;
  }
  auto cd = canonical_inside(project_canon, join_path(project_canon, spec.path));
  if (!cd || same_path(*cd, project_canon)) {
    error = "plugin \"" + spec.name + "\": path \"" + spec.path + "\" leaves the project or is the project root";
    return false;
  }
  out.package_dir = *cd;
  std::string merr;
  auto manifest_real = canonical_inside(out.package_dir, join_path(out.package_dir, "tureen-plugin.json"));
  if (!manifest_real) {
    error = "plugin \"" + spec.name + "\": tureen-plugin.json leaves the package or does not exist";
    return false;
  }
  if (!read_regular(*manifest_real, 1u << 20, out.manifest_text, merr)) {
    error = "plugin \"" + spec.name + "\": tureen-plugin.json: " + merr;
    return false;
  }
  auto m = plugin::parse_manifest(out.manifest_text, merr);
  if (!m) {
    error = "plugin \"" + spec.name + "\": tureen-plugin.json: " + merr;
    return false;
  }
  if (m->name != spec.name) {
    error = "plugin \"" + spec.name + "\": tureen-plugin.json name is \"" + m->name + "\"";
    return false;
  }
  if (!plugin::valid_package_path(m->ops_path) || m->ops_path.find('/') == std::string::npos) {
    error = "plugin \"" + spec.name + "\": invalid ops path \"" + m->ops_path + "\"";
    return false;
  }
  auto ops_real = canonical_inside(out.package_dir, join_path(out.package_dir, m->ops_path));
  if (!ops_real) {
    error = "plugin \"" + spec.name + "\": ops path \"" + m->ops_path + "\" leaves the package or does not exist";
    return false;
  }
  if (!read_regular(*ops_real, 2u << 20, out.ops_text, merr)) {
    error = "plugin \"" + spec.name + "\": " + m->ops_path + ": " + merr;
    return false;
  }
  auto ops = plugin::parse_ops(out.ops_text, m->name, merr);
  if (!ops) {
    error = "plugin \"" + spec.name + "\": " + m->ops_path + ": " + merr;
    return false;
  }
  if (!plugin::validate_package(*m, *ops, merr)) {
    error = "plugin \"" + spec.name + "\": " + merr;
    return false;
  }
  if (m->abi != 1) {
    error = "plugin \"" + spec.name + "\": unsupported sidecar protocol ABI " + std::to_string(m->abi) +
            " (this runtime supports 1)";
    return false;
  }
  if (plugin::compare_versions(m->min_runtime, version()) > 0) {
    error = "plugin \"" + spec.name + "\": requires runtime " + m->min_runtime + ", this CLI is " + version();
    return false;
  }
  out.manifest = std::move(*m);
  out.ops = std::move(*ops);
  uint64_t manifest_size = 0;
  hash_bytes(out.manifest_text, manifest_size, out.manifest_hash);
  out.ops_size = out.ops_text.size();
  out.ops_hash = store::blake3_hex(out.ops_text);
  return true;
}

bool verify_package_file(const std::string &root, const std::string &package_dir, const std::string &rel,
                         const std::string &target, uint64_t expected_size, const std::string &expected_hash,
                         std::string &error) {
  if (!plugin::valid_package_path(rel)) {
    error = "invalid package path \"" + rel + "\"";
    return false;
  }
  auto real = canonical_inside(package_dir, join_path(package_dir, rel));
  if (!real || !is_file(*real)) {
    error = "missing package file \"" + rel + "\"";
    return false;
  }
  auto bytes = read_file(*real, 512ull << 20);
  if (!bytes) {
    error = "\"" + rel + "\": cannot read or larger than 512 MiB";
    return false;
  }
  if (bytes->size() != expected_size) {
    error = "\"" + rel + "\": size differs from tureen.lock";
    return false;
  }
  if (store::blake3_hex(*bytes) != expected_hash) {
    error = "\"" + rel + "\": BLAKE3 differs from tureen.lock";
    return false;
  }
  (void)root;
  (void)target;
  return true;
}

bool check_plugin_lock_entry(const ResolvedPlugin &p, const store::Lockfile &lock, Error &err) {
  if (lock.version != 2) {
    err = {"E_LOCK_MISMATCH",
           "plugin \"" + p.spec.name + "\": tureen.lock is version 1; run `tureen plugin lock` to write lockfileVersion 2",
           "run `tureen plugin lock " + p.spec.name + "`", kVerification};
    return false;
  }
  const store::PluginLockEntry *entry = nullptr;
  for (const auto &e : lock.plugins)
    if (e.name == p.spec.name) entry = &e;
  if (!entry) {
    err = {"E_LOCK_MISMATCH", "plugin \"" + p.spec.name + "\" has no entry in tureen.lock",
           "run `tureen plugin lock " + p.spec.name + "`", kVerification};
    return false;
  }
  if (entry->version != p.manifest.version || entry->abi != p.manifest.abi || entry->manifest != p.manifest_hash) {
    err = {"E_LOCK_MISMATCH", "plugin \"" + p.spec.name + "\": tureen-plugin.json differs from tureen.lock",
           "run `tureen plugin lock " + p.spec.name + "`", kVerification};
    return false;
  }
  std::map<std::string, const store::PluginFilePin *> pins;
  for (const auto &f : entry->files) pins[f.path] = &f;
  auto check = [&](const std::string &rel, const std::string &target) {
    auto it = pins.find(rel);
    if (it == pins.end()) {
      err = {"E_LOCK_MISMATCH", "plugin \"" + p.spec.name + "\": tureen.lock does not pin \"" + rel + "\"",
             "run `tureen plugin lock " + p.spec.name + "`", kVerification};
      return false;
    }
    if (it->second->target != target) {
      err = {"E_LOCK_MISMATCH", "plugin \"" + p.spec.name + "\": target pin differs for \"" + rel + "\"",
             "run `tureen plugin lock " + p.spec.name + "`", kVerification};
      return false;
    }
    std::string why;
    if (!verify_package_file("", p.package_dir, rel, target, it->second->size, it->second->blake3, why)) {
      err = {"E_LOCK_MISMATCH", "plugin \"" + p.spec.name + "\": " + why,
             "run `tureen plugin lock " + p.spec.name + "`", kVerification};
      return false;
    }
    return true;
  };
  if (!check(p.manifest.ops_path, "")) return false;
  for (const auto &t : p.manifest.targets)
    if (!check(t.second, t.first)) return false;
  if (pins.size() != p.manifest.targets.size() + 1) {
    err = {"E_LOCK_MISMATCH", "plugin \"" + p.spec.name + "\": tureen.lock pins extra files",
           "run `tureen plugin lock " + p.spec.name + "`", kVerification};
    return false;
  }
  return true;
}

bool write_text_file(const std::string &path, const std::string &text) {
  std::error_code ec;
  fs::create_directories(fs::path(path).parent_path(), ec);
  return write_file(path, text);
}

bool plugin_target_path(const std::string &package_dir, const std::string &rel, std::string &real, std::string &error) {
  if (!plugin::valid_package_path(rel)) {
    error = "invalid target path \"" + rel + "\"";
    return false;
  }
  auto r = canonical_inside(package_dir, join_path(package_dir, rel));
  if (!r || !is_file(*r)) {
    error = "target file \"" + rel + "\" does not exist or leaves the package";
    return false;
  }
  real = *r;
  return true;
}

std::string md_escape(const std::string &s) {
  std::string o;
  for (char c : s) {
    if (c == '<') o += "&lt;";
    else if (c == '>') o += "&gt;";
    else if (c == '|') o += "\\|";
    else o += c;
  }
  return o;
}

std::string pascal(const std::string &s) {
  std::string o;
  bool up = true;
  for (char c : s) {
    if (!std::isalnum(static_cast<unsigned char>(c))) {
      up = true;
      continue;
    }
    o.push_back(up ? static_cast<char>(std::toupper(static_cast<unsigned char>(c))) : c);
    up = false;
  }
  return o;
}

bool ts_identifier(std::string_view s) {
  if (s.empty()) return false;
  unsigned char c0 = static_cast<unsigned char>(s[0]);
  if (!(std::isalpha(c0) || c0 == '_' || c0 == '$')) return false;
  for (size_t i = 1; i < s.size(); i++) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    if (!(std::isalnum(c) || c == '_' || c == '$')) return false;
  }
  return true;
}

std::string ts_prop_name(const std::string &s) {
  if (ts_identifier(s)) return s;
  std::string o;
  json::write_string(o, s);
  return o;
}

std::string ts_schema(const plugin::Schema &s, int indent, bool result_ctx, bool raw_result) {
  auto type_of = [&](const plugin::Schema &x, int ind, bool res, bool raw) -> std::string {
    if (x.type == "any") return "unknown";
    if (x.type == "null") return "null";
    if (x.type == "boolean") return "boolean";
    if (x.type == "integer" || x.type == "number") return "number";
    if (x.type == "string") {
      if (x.enums.empty()) return "string";
      std::string o;
      for (size_t i = 0; i < x.enums.size(); i++) o += (i ? " | " : "") + std::string("\"") + x.enums[i] + "\"";
      return o;
    }
    if (x.type == "bytes") return "Uint8Array";
    if (x.type == "stream") {
      if (res && raw) return "number";
      if (!res) return "ReadableStream<Uint8Array> | ArrayBuffer | ArrayBufferView | Blob";
      return "ReadableStream<Uint8Array>";
    }
    if (x.type == "array") {
      std::string t = x.items ? ts_schema(*x.items, ind, false, false) : std::string("unknown");
      if (t.find(' ') != std::string::npos && t.front() != '{') t = "(" + t + ")";
      return t + "[]";
    }
    if (x.type == "object") {
      if (x.properties.empty() && x.additional) return "Record<string, " + ts_schema(*x.additional, ind, false, false) + ">";
      if (x.properties.empty()) return "Record<string, never>";
      std::string pad(ind + 2, ' '), o = "{\n";
      for (const auto &p : x.properties) {
        if (p.schema->description.size()) o += pad + "/** " + p.schema->description + " */\n";
        o += pad + ts_prop_name(p.name) + (p.required ? "" : "?") + ": " + ts_schema(*p.schema, ind + 2, res, raw) + ";\n";
      }
      return o + std::string(ind, ' ') + "}";
    }
    return "unknown";
  };
  std::string t = type_of(s, indent, result_ctx, raw_result);
  if (s.nullable) t += " | null";
  return t;
}

std::string generate_ts(const plugin::Manifest &m, const plugin::OpsFile &ops, const std::string &api_spec) {
  std::ostringstream o;
  bool uses_invoke = false, uses_binary = false, uses_stream = false, uses_listen = false;
  for (const auto &op : ops.ops) {
    if (op.returns_bytes) uses_binary = true;
    else uses_invoke = true;
    for (const auto &s : op.output_streams) (void)s;
    if (!op.output_streams.empty()) uses_stream = true;
  }
  if (!ops.events.empty()) uses_listen = true;
  o << "// Generated by `tureen plugin generate` from " << m.ops_path << ". Do not edit.\n"
    << "/**\n * " << ops.summary << "\n * @module\n */\n"
    << "import { ";
  bool first = true;
  auto imp = [&](const char *name, bool type_only = false) {
    if (!first) o << ", ";
    first = false;
    if (type_only) o << "type ";
    o << name;
  };
  if (uses_invoke) imp("invoke");
  if (uses_binary) imp("invokeBinary");
  if (uses_stream) imp("stream");
  if (uses_listen) imp("listen");
  imp("CallOptions", true);
  o << " } from \"" << api_spec << "\";\n";
  for (const auto &op : ops.ops) {
    std::string P = pascal(op.name);
    std::string param_type = ts_schema(*op.params, 0, false, false);
    if (!op.params->properties.empty())
      o << "\nexport interface " << P << "Params " << param_type << "\n";
    bool has_result_obj = op.result->type == "object" && !op.result->properties.empty();
    auto has_stream_result = !op.output_streams.empty();
    std::string public_type, raw_type;
    if (op.returns_bytes) public_type = "Uint8Array";
    else if (has_result_obj) {
      o << "\nexport interface " << P << "Result " << ts_schema(*op.result, 0, true, false) << "\n";
      public_type = P + "Result";
      if (has_stream_result) {
        o << "\ninterface " << P << "RawResult " << ts_schema(*op.result, 0, true, true) << "\n";
        raw_type = P + "RawResult";
      } else {
        raw_type = public_type;
      }
    } else {
      public_type = ts_schema(*op.result, 0, true, false);
      raw_type = public_type;
    }
    o << "\n/**\n * " << op.summary << "\n *\n * Permission: `" << op.permission << "`.";
    if (op.scope.present) o << " Scope: `" << op.scope.name << "` on `" << op.scope.param << "`.";
    o << "\n * @since " << op.since << " (" << op.stability << ")\n */\n";
    bool has_params = !op.params->properties.empty();
    bool all_optional = true;
    for (const auto &p : op.params->properties) all_optional = all_optional && !p.required;
    std::string params_decl = has_params ? ("params: " + P + "Params" + (all_optional ? " = {}" : "")) : "";
    if (op.returns_bytes) {
      std::string sig = params_decl;
      if (op.body) sig += std::string(sig.empty() ? "" : ", ") + "data: ArrayBuffer | ArrayBufferView | Blob";
      sig += std::string(sig.empty() ? "" : ", ") + "options?: CallOptions";
      o << "export function " << op.name << "(" << sig << "): Promise<Uint8Array> {\n";
      std::string args_expr = has_params ? "params" : "{}";
      std::string stream_opt;
      if (!op.input_streams.empty()) {
        o << "  const args: Record<string, unknown> = { ...params };\n";
        stream_opt = "streams: { ";
        for (size_t i = 0; i < op.input_streams.size(); i++) {
          std::string key;
          json::write_string(key, op.input_streams[i]);
          o << "  const _stream" << i << " = params[" << key << "];\n";
          o << "  delete args[" << key << "];\n";
          stream_opt += (i ? ", " : "") + ts_prop_name(op.input_streams[i]) + ": _stream" + std::to_string(i);
        }
        args_expr = "args";
        stream_opt += " }, ";
      }
      if (op.body) o << "  return invokeBinary(\"" << op.op << "\", " << args_expr
                     << ", { ...options, body: data, binary: true }) as Promise<Uint8Array>;\n";
      else o << "  return invokeBinary(\"" << op.op << "\", " << args_expr
             << ", { ...options, " << stream_opt << "binary: true }) as Promise<Uint8Array>;\n";
      o << "}\n";
      continue;
    }
    std::string sig = params_decl + (params_decl.empty() ? "" : ", ") + "options?: CallOptions";
    bool use_byte = op.body;
    if (op.body) sig = params_decl + (params_decl.empty() ? "" : ", ") + "data: ArrayBuffer | ArrayBufferView | Blob, options?: CallOptions";
    o << "export function " << op.name << "(" << sig << "): Promise<" << public_type << "> {\n";
    std::string args_expr = has_params ? "params" : "{}";
    std::string opts = "options";
    if (!op.input_streams.empty()) {
      o << "  const args: Record<string, unknown> = { ...params };\n";
      opts = "{ ...options, streams: { ";
      for (size_t i = 0; i < op.input_streams.size(); i++) {
        std::string key;
        json::write_string(key, op.input_streams[i]);
        o << "  const _stream" << i << " = params[" << key << "];\n";
        o << "  delete args[" << key << "];\n";
        opts += (i ? ", " : "") + ts_prop_name(op.input_streams[i]) + ": _stream" + std::to_string(i);
      }
      args_expr = "args";
      opts += " } }";
    }
    std::string call = (use_byte ? "invokeBinary<" : "invoke<") + raw_type + ">(\"" + op.op + "\", " +
                       args_expr + ", " +
                       (op.body ? "{ ...options, body: data }" : opts) + ")";
    if (has_stream_result) {
      o << "  return " << call << ".then((r) => ({\n    ...r,\n";
      for (const auto &p : op.result->properties) {
        if (p.schema->type == "stream")
          o << "    " << p.name << ": stream((r as unknown as Record<string, number>)." << p.name << "),\n";
      }
      o << "  }));\n";
    } else {
      o << "  return " << call << ";\n";
    }
    o << "}\n";
  }
  for (const auto &e : ops.events) {
    std::string ev = e.event.substr(ops.module.size() + 1);
    std::string P = pascal(ev);
    std::string t = ts_schema(*e.payload, 0, false, false);
    if (e.payload->type == "object" && !e.payload->properties.empty()) {
      o << "\nexport interface " << P << "Event " << t << "\n";
      t = P + "Event";
    }
    o << "\n/**\n * " << e.summary << "\n *\n * Event `" << e.event
      << "`. Returns a function that removes the listener.\n */\n"
      << "export function on" << P << "(fn: (payload: " << t << ") => void): () => void {\n"
      << "  return listen<" << t << ">(\"" << e.event << "\", fn);\n}\n";
  }
  return o.str();
}

std::string generate_md(const plugin::Manifest &m, const plugin::OpsFile &ops) {
  std::ostringstream o;
  o << "<!-- Generated by `tureen plugin generate` from " << m.ops_path << ". Do not edit. -->\n"
    << "# Plugin `" << m.name << "`\n\n" << ops.summary << "\n\nVersion " << m.version << ", sidecar protocol ABI "
    << m.abi << ".\n\n## Permissions\n\n| Permission | Grants |\n|---|---|\n";
  for (const auto &p : ops.permissions) o << "| `" << p.first << "` | " << md_escape(p.second) << " |\n";
  o << "\n## Operations\n";
  for (const auto &op : ops.ops) {
    o << "\n### `" << op.op << "`\n\n" << md_escape(op.summary) << "\n\n- Permission: `" << op.permission << "`\n";
    if (op.scope.present)
      o << "- Scope: `" << op.scope.name << "` (" << op.scope.kind << ") on `" << op.scope.param << "`"
        << (op.scope.required ? ", allow rule required" : ", optional") << "\n";
    std::string pl;
    for (const auto &p : op.platforms) pl += (pl.empty() ? "" : ", ") + p;
    o << "- Platforms: " << pl << "\n- Since " << op.since << ", " << op.stability << "\n";
    if (op.body) o << "- Takes bytes as the call body\n";
    if (!op.input_streams.empty()) {
      o << "- Input streams: ";
      for (size_t i = 0; i < op.input_streams.size(); i++)
        o << (i ? ", " : "") << "`" << op.input_streams[i] << "`";
      o << "\n";
    }
    if (!op.output_streams.empty()) {
      o << "- Output streams: ";
      for (size_t i = 0; i < op.output_streams.size(); i++)
        o << (i ? ", " : "") << "`" << op.output_streams[i] << "`";
      o << "\n";
    }
    if (!op.params->properties.empty()) {
      o << "\n| Parameter | Type | Required | Description |\n|---|---|---|---|\n";
      for (const auto &p : op.params->properties)
        o << "| `" << p.name << "` | `" << md_escape(p.schema->type) << "` | " << (p.required ? "yes" : "no") << " | "
          << md_escape(p.schema->description) << " |\n";
    }
    o << "\nResult type: `" << (op.returns_bytes ? "bytes" : md_escape(op.result->type)) << "`\n";
  }
  if (!ops.events.empty()) {
    o << "\n## Events\n";
    for (const auto &e : ops.events) o << "\n### `" << e.event << "`\n\n" << md_escape(e.summary) << "\n";
  }
  return o.str();
}

}  // namespace

const plugin::CompiledOps::Entry *PluginCatalog::find(std::string_view op) const {
  for (const auto *e : ops)
    if (e->name == op) return e;
  return nullptr;
}

bool resolve_plugins(const std::string &project, const Manifest &m, std::vector<ResolvedPlugin> &out, Error &err,
                     bool require_lock) {
  out.clear();
  auto root = real_path(project);
  if (!root) {
    err = {"E_CONFIG", "cannot resolve project directory", "", kConfig};
    return false;
  }
  std::optional<store::Lockfile> lock;
  if (require_lock) {
    lock = store::read_lockfile_full(*root, err);
    if (!lock) return false;
    if (!m.plugins.empty() && lock->version != 2) {
      err = {"E_LOCK_MISMATCH", "tureen.lock is version 1; declared plugins need lockfileVersion 2",
             "run `tureen plugin lock`", kVerification};
      return false;
    }
  }
  std::set<std::string> names;
  for (const auto &spec : m.plugins) {
    if (!names.insert(spec.name).second) {
      err = {"E_CONFIG", "duplicate plugin \"" + spec.name + "\"", "", kConfig};
      return false;
    }
    ResolvedPlugin rp;
    std::string why;
    if (!resolve_package(*root, spec, rp, why)) {
      err = {"E_CONFIG", "tureen.json: " + why, "run `tureen doctor`", kConfig};
      return false;
    }
    if (lock)
      if (!check_plugin_lock_entry(rp, *lock, err)) return false;
    out.push_back(std::move(rp));
  }
  // Capability permission names are validated here so build, dev, lock and
  // list refuse unknown plugin permissions just like the runtime loader.
  std::set<std::string> plugin_names, plugin_perms;
  for (const auto &rp : out) {
    plugin_names.insert(rp.manifest.name);
    for (const auto &p : rp.ops.permissions) plugin_perms.insert(p.first);
  }
  auto known = [&](const std::string &perm) {
    if (ops::find_permission(perm)) return true;
    if (plugin_perms.count(perm)) return true;
    if (perm.size() > 2 && perm.compare(perm.size() - 2, 2, ":*") == 0) {
      std::string mod = perm.substr(0, perm.size() - 2);
      if (plugin_names.count(mod)) return true;
      for (size_t i = 0; i < ops::kPermissionCount; i++)
        if (mod == ops::kPermissions[i].module) return true;
    }
    return false;
  };
  for (const auto &cap : m.capabilities) {
    for (const auto &p : cap.permissions)
      if (!known(p)) {
        err = {"E_CONFIG", "tureen.json: capabilities." + cap.id + ": unknown permission \"" + p + "\"",
               "run `tureen doctor`", kConfig};
        return false;
      }
    for (const auto &p : cap.deny)
      if (!known(p)) {
        err = {"E_CONFIG", "tureen.json: capabilities." + cap.id + ": unknown permission \"" + p + "\"",
               "run `tureen doctor`", kConfig};
        return false;
      }
  }
  return true;
}

bool load_plugin_catalog(const std::string &project, const Manifest &m, PluginCatalog &cat, Error &err,
                         bool require_lock) {
  cat = PluginCatalog{};
  if (!resolve_plugins(project, m, cat.resolved, err, require_lock)) return false;
  for (const auto &rp : cat.resolved) {
    auto table = std::make_unique<plugin::CompiledOps>();
    std::string why;
    if (!table->build(rp.manifest.name, rp.ops, why)) {
      err = {"E_CONFIG", "plugin \"" + rp.manifest.name + "\": " + why, "", kConfig};
      return false;
    }
    for (const auto &e : table->entries()) {
      if (ops::find(e.first)) {
        err = {"E_CONFIG", "plugin operation \"" + e.first + "\" collides with a core operation", "", kConfig};
        return false;
      }
      cat.ops.push_back(e.second.get());
    }
    for (const auto &p : rp.ops.permissions) cat.permissions.push_back(p);
    cat.tables.push_back(std::move(table));
  }
  std::string why;
  if (!validate_plugin_capabilities(m, cat, why)) {
    err = {"E_CONFIG", "tureen.json: " + why, "run `tureen doctor`", kConfig};
    return false;
  }
  return true;
}

bool validate_plugin_capabilities(const Manifest &m, const PluginCatalog &cat, std::string &error) {
  std::set<std::string> plugin_perms, plugins;
  for (const auto &rp : cat.resolved) plugins.insert(rp.manifest.name);
  for (const auto &p : cat.permissions) plugin_perms.insert(p.first);
  auto known = [&](const std::string &perm) {
    if (ops::find_permission(perm)) return true;
    if (plugin_perms.count(perm)) return true;
    // Wildcard module:* is valid for a core module or a declared plugin.
    if (perm.size() > 2 && perm.compare(perm.size() - 2, 2, ":*") == 0) {
      std::string mod = perm.substr(0, perm.size() - 2);
      if (plugins.count(mod)) return true;
      for (size_t i = 0; i < ops::kPermissionCount; i++)
        if (mod == ops::kPermissions[i].module) return true;
    }
    return false;
  };
  for (const auto &cap : m.capabilities) {
    for (const auto &p : cap.permissions)
      if (!known(p)) {
        error = "capabilities." + cap.id + ": unknown permission \"" + p + "\"";
        return false;
      }
    for (const auto &p : cap.deny)
      if (!known(p)) {
        error = "capabilities." + cap.id + ": unknown permission \"" + p + "\"";
        return false;
      }
  }
  return true;
}

bool build_plugin_registry(const std::string &project, const Manifest &m, const std::string &target,
                           const std::string &base_dir, std::vector<PluginBuildInfo> &out,
                           std::string &registry_json, Error &err) {
  (void)base_dir;
  std::vector<PluginBuildInfo> built;
  std::vector<ResolvedPlugin> resolved;
  if (!resolve_plugins(project, m, resolved, err, true)) return false;
  Value root = Value::object();
  Value arr = Value::array();
  for (const auto &rp : resolved) {
    auto tit = rp.manifest.targets.find(target);
    if (tit == rp.manifest.targets.end()) {
      err = {"E_UNSUPPORTED",
             "plugin \"" + rp.manifest.name + "\" has no binary for target " + target,
             "add targets." + target + " to its tureen-plugin.json and run `tureen plugin lock`", kEnvironment};
      return false;
    }
    std::string source, why;
    if (!plugin_target_path(rp.package_dir, tit->second, source, why)) {
      err = {"E_CONFIG", "plugin \"" + rp.manifest.name + "\": " + why, "", kConfig};
      return false;
    }
    auto bytes = read_file(source, 512ull << 20);
    if (!bytes) {
      err = {"E_IO", "plugin \"" + rp.manifest.name + "\": cannot read target binary", "", kFailure};
      return false;
    }
    PluginBuildInfo info;
    info.name = rp.manifest.name;
    info.version = rp.manifest.version;
    info.min_runtime = rp.manifest.min_runtime;
    info.abi = rp.manifest.abi;
    info.binary_source = source;
    info.binary_rel = "sidecars/" + rp.manifest.name + "/" + fs::path(tit->second).filename().generic_string();
    info.size = bytes->size();
    info.blake3 = store::blake3_hex(*bytes);
    info.start = rp.spec.start;
    built.push_back(info);
    std::string raw_ops = rp.ops_text;
    auto parsed_ops = json::parse(raw_ops, json::Limits{2u << 20, 64});
    if (!parsed_ops.ok()) {
      err = {"E_CONFIG", "plugin \"" + rp.manifest.name + "\": ops file is not valid JSON", "", kConfig};
      return false;
    }
    Value pv = Value::object();
    pv.set("name", Value::string(info.name));
    pv.set("version", Value::string(info.version));
    pv.set("minRuntime", Value::string(info.min_runtime));
    pv.set("abi", Value::number(info.abi));
    pv.set("binary", Value::string(info.binary_rel));
    pv.set("size", Value::number(static_cast<int64_t>(info.size)));
    pv.set("blake3", Value::string(info.blake3));
    pv.set("start", Value::string(info.start));
    Value perms = Value::array();
    for (const auto &p : rp.manifest.permissions) perms.push(Value::string(p));
    pv.set("permissions", std::move(perms));
    pv.set("ops", std::move(parsed_ops.value));
    arr.push(std::move(pv));
  }
  root.set("plugins", std::move(arr));
  registry_json = json::write(root);
  out = std::move(built);
  return true;
}

bool stage_plugin_binaries(const std::vector<PluginBuildInfo> &infos, const std::string &stage,
                           const std::string &exe_dir_rel, Error &err) {
  std::error_code ec;
  for (const auto &pi : infos) {
    std::string rel = exe_dir_rel.empty() ? pi.binary_rel : exe_dir_rel + "/" + pi.binary_rel;
    std::string dest = join_path(stage, rel);
    fs::create_directories(fs::path(dest).parent_path(), ec);
    if (ec) {
      err = {"E_BUNDLE", "cannot create sidecar directory for plugin \"" + pi.name + "\"", "", kConfig};
      return false;
    }
    if (is_file(dest)) {
      err = {"E_BUNDLE", "sidecar destination already exists for plugin \"" + pi.name + "\"", "", kConfig};
      return false;
    }
    std::error_code cp;
    fs::copy_file(fs::u8path(pi.binary_source), fs::u8path(dest), fs::copy_options::none, cp);
    if (cp) {
      err = {"E_BUNDLE", "cannot stage sidecar for plugin \"" + pi.name + "\": " + cp.message(), "", kConfig};
      return false;
    }
#if !defined(_WIN32)
    if (::chmod(dest.c_str(), 0755) != 0) {
      err = {"E_BUNDLE", "cannot set the executable bit on the staged sidecar for \"" + pi.name + "\"", "", kConfig};
      return false;
    }
#endif
    auto staged = read_file(dest, 512ull << 20);
    if (!staged || staged->size() != pi.size || store::blake3_hex(*staged) != pi.blake3) {
      err = {"E_LOCK_MISMATCH", "plugin \"" + pi.name + "\": staged binary differs from tureen.lock",
             "run `tureen plugin lock " + pi.name + "` and rebuild", kVerification};
      return false;
    }
  }
  return true;
}

std::vector<std::pair<std::string, std::string>> build_sign_targets(
    const std::string &stage, const std::string &main_rel, const std::string &exe_dir_rel,
    const std::vector<PluginBuildInfo> &infos) {
  std::vector<std::pair<std::string, std::string>> targets;
  auto staged_path = [&](const std::string &rel) {
    return (fs::u8path(stage) / fs::u8path(rel)).u8string();
  };
  targets.push_back({staged_path(main_rel), std::string()});
  for (const auto &pi : infos) {
    std::string rel = exe_dir_rel.empty() ? pi.binary_rel : exe_dir_rel + "/" + pi.binary_rel;
    targets.push_back({staged_path(rel), pi.name});
  }
  return targets;
}

bool build_dev_plugin_registry(const std::string &project, const Manifest &m, const std::string &target,
                               std::vector<PluginBuildInfo> &out, std::string &registry_json, Error &err) {
  std::vector<PluginBuildInfo> built;
  std::vector<ResolvedPlugin> resolved;
  if (!resolve_plugins(project, m, resolved, err, true)) return false;
  Value root = Value::object();
  Value arr = Value::array();
  for (const auto &rp : resolved) {
    auto tit = rp.manifest.targets.find(target);
    if (tit == rp.manifest.targets.end()) {
      err = {"E_UNSUPPORTED",
             "plugin \"" + rp.manifest.name + "\" has no binary for target " + target,
             "add targets." + target + " to its tureen-plugin.json and run `tureen plugin lock`", kEnvironment};
      return false;
    }
    std::string source, why;
    if (!plugin_target_path(rp.package_dir, tit->second, source, why)) {
      err = {"E_CONFIG", "plugin \"" + rp.manifest.name + "\": " + why, "", kConfig};
      return false;
    }
    auto bytes = read_file(source, 512ull << 20);
    if (!bytes) {
      err = {"E_IO", "plugin \"" + rp.manifest.name + "\": cannot read target binary", "", kFailure};
      return false;
    }
    PluginBuildInfo info;
    info.name = rp.manifest.name;
    info.version = rp.manifest.version;
    info.min_runtime = rp.manifest.min_runtime;
    info.abi = rp.manifest.abi;
    info.binary_source = source;
    info.binary_rel = rp.spec.path + "/" + tit->second;
    info.size = bytes->size();
    info.blake3 = store::blake3_hex(*bytes);
    info.start = rp.spec.start;
    built.push_back(info);
    auto parsed_ops = json::parse(rp.ops_text, json::Limits{2u << 20, 64});
    if (!parsed_ops.ok()) {
      err = {"E_CONFIG", "plugin \"" + rp.manifest.name + "\": ops file is not valid JSON", "", kConfig};
      return false;
    }
    Value pv = Value::object();
    pv.set("name", Value::string(info.name));
    pv.set("version", Value::string(info.version));
    pv.set("minRuntime", Value::string(info.min_runtime));
    pv.set("abi", Value::number(info.abi));
    pv.set("binary", Value::string(info.binary_rel));
    pv.set("size", Value::number(static_cast<int64_t>(info.size)));
    pv.set("blake3", Value::string(info.blake3));
    pv.set("start", Value::string(info.start));
    Value perms = Value::array();
    for (const auto &p : rp.manifest.permissions) perms.push(Value::string(p));
    pv.set("permissions", std::move(perms));
    pv.set("ops", std::move(parsed_ops.value));
    arr.push(std::move(pv));
  }
  root.set("plugins", std::move(arr));
  registry_json = json::write(root);
  out = std::move(built);
  return true;
}

namespace {

const char *kPluginHelp =
    "Usage:\n"
    "  tureen plugin lock [<name>] [--project <dir>] [--json]\n"
    "  tureen plugin verify [<name>] [--project <dir>] [--json]\n"
    "  tureen plugin list [--project <dir>] [--json]\n"
    "  tureen plugin generate <name> [--out <dir>] [--api <specifier>] [--project <dir>] [--json]\n\n"
    "Plugins are local packages under tureen.json `plugins` (tureen-plugin.json + ops/<name>.json +\n"
    "prebuilt/<target>/ binaries). `lock` validates them and writes tureen.lock version 2 with\n"
    "BLAKE3 hashes; `verify` checks the lock without writing; `generate` writes TypeScript\n"
    "bindings (js/index.ts) and docs (<name>.md).\n";

bool read_project_manifest(const Args &a, std::string &project, Manifest &m, Error &err) {
  auto dir = project_from(a, err);
  if (!dir) return false;
  project = *dir;
  auto text = read_file(join_path(project, "tureen.json"), 1u << 20);
  std::string merr;
  auto parsed = text ? parse_manifest(*text, merr) : std::nullopt;
  if (!parsed) {
    err = {"E_CONFIG", "tureen.json: " + (text ? merr : "cannot read"), "run `tureen doctor`", kConfig};
    return false;
  }
  m = std::move(*parsed);
  return true;
}

int lock_cmd(const Args &a, bool json_out, const std::string &project, const Manifest &m) {
  Error err;
  auto root = real_path(project);
  if (!root) return report({"E_CONFIG", "cannot resolve project directory", "", kConfig}, json_out);
  auto lock = store::read_lockfile_full(project, err);
  if (!lock) return report(err, json_out);
  lock->version = 2;
  std::optional<std::string> only = a.positional.empty() ? std::nullopt : std::optional<std::string>(a.positional[0]);
  if (a.positional.size() > 1) return report({"E_USAGE", "lock takes at most one plugin name", "", kUsage}, json_out);
  std::set<std::string> selected;
  std::vector<ResolvedPlugin> resolved;
  if (!resolve_plugins(project, m, resolved, err, false)) return report(err, json_out);
  for (auto &rp : resolved) {
    if (only && rp.manifest.name != *only) {
      // Keep existing entries for unselected plugins pinned as novalidation? They were validated too.
      continue;
    }
    if (only) selected.insert(rp.manifest.name);
    store::PluginLockEntry e;
    e.name = rp.manifest.name;
    e.version = rp.manifest.version;
    e.abi = rp.manifest.abi;
    e.manifest = rp.manifest_hash;
    bool have_ops = false;
    for (const auto &pin : lock->plugins) {
      if (pin.name != e.name) continue;
      for (const auto &f : pin.files) {
        if (f.path == rp.manifest.ops_path && f.target.empty()) {
          have_ops = true;
          break;
        }
      }
    }
    (void)have_ops;
    store::PluginFilePin ops_pin;
    ops_pin.path = rp.manifest.ops_path;
    ops_pin.size = rp.ops_size;
    ops_pin.blake3 = rp.ops_hash;
    e.files.push_back(std::move(ops_pin));
    for (const auto &t : rp.manifest.targets) {
      std::string source, why;
      if (!plugin_target_path(rp.package_dir, t.second, source, why)) {
        return report({"E_CONFIG", "plugin \"" + rp.manifest.name + "\": " + why, "", kConfig}, json_out);
      }
      auto bytes = read_file(source, 512ull << 20);
      if (!bytes) return report({"E_IO", "plugin \"" + rp.manifest.name + "\": cannot read \"" + t.second + "\"", "", kFailure}, json_out);
      store::PluginFilePin pin;
      pin.path = t.second;
      pin.target = t.first;
      pin.size = bytes->size();
      pin.blake3 = store::blake3_hex(*bytes);
      e.files.push_back(std::move(pin));
    }
    lock->plugins.erase(std::remove_if(lock->plugins.begin(), lock->plugins.end(),
                                       [&](const store::PluginLockEntry &x) { return x.name == e.name; }),
                        lock->plugins.end());
    lock->plugins.push_back(std::move(e));
  }
  if (only) {
    bool found = false;
    for (const auto &rp : resolved) found = found || rp.manifest.name == *only;
    if (!found)
      return report({"E_NOT_FOUND", "plugin \"" + *only + "\" is not declared in tureen.json", "", kConfig}, json_out);
  }
  if (!store::write_lockfile_full(project, *lock, err)) return report(err, json_out);
  if (!resolve_plugins(project, m, resolved, err, true)) return report(err, json_out);
  if (json_out) {
    Value out = Value::object();
    out.set("lockfileVersion", Value::number(2));
    out.set("locked", Value::number(static_cast<int64_t>(lock->plugins.size())));
    Value names = Value::array();
    for (const auto &p : lock->plugins) names.push(Value::string(p.name));
    out.set("plugins", std::move(names));
    print_ok(out);
  } else {
    std::printf("locked %zu plugin%s in tureen.lock version 2\n", lock->plugins.size(),
                lock->plugins.size() == 1 ? "" : "s");
  }
  return 0;
}

int verify_cmd(const Args &a, bool json_out, const std::string &project, const Manifest &m) {
  std::optional<std::string> only = a.positional.empty() ? std::nullopt : std::optional<std::string>(a.positional[0]);
  if (a.positional.size() > 1) return report({"E_USAGE", "verify takes at most one plugin name", "", kUsage}, json_out);
  std::vector<ResolvedPlugin> resolved;
  Error err;
  if (!resolve_plugins(project, m, resolved, err, true)) return report(err, json_out);
  if (only) {
    bool found = false;
    for (const auto &rp : resolved) found = found || rp.manifest.name == *only;
    if (!found)
      return report({"E_NOT_FOUND", "plugin \"" + *only + "\" is not declared in tureen.json", "", kConfig}, json_out);
  }
  PluginCatalog cat;
  if (!load_plugin_catalog(project, m, cat, err, true)) return report(err, json_out);
  if (json_out) {
    Value out = Value::object();
    out.set("verified", Value::number(static_cast<int64_t>(resolved.size())));
    Value names = Value::array();
    for (const auto &rp : resolved) names.push(Value::string(rp.manifest.name));
    out.set("plugins", std::move(names));
    print_ok(out);
  } else {
    std::printf("verified %zu plugin%s against tureen.lock version 2\n", resolved.size(),
                resolved.size() == 1 ? "" : "s");
  }
  return 0;
}

int list_cmd(const Args &a, bool json_out, const std::string &project, const Manifest &m) {
  if (!a.positional.empty()) return report({"E_USAGE", "list takes no arguments", "", kUsage}, json_out);
  Error err;
  std::vector<ResolvedPlugin> resolved;
  if (!resolve_plugins(project, m, resolved, err, false)) return report(err, json_out);
  auto lock = store::read_lockfile_full(project, err);
  if (!lock) return report(err, json_out);
  Value arr = Value::array();
  for (const auto &rp : resolved) {
    Value v = Value::object();
    v.set("name", Value::string(rp.manifest.name));
    v.set("version", Value::string(rp.manifest.version));
    v.set("abi", Value::number(rp.manifest.abi));
    v.set("path", Value::string(rp.spec.path));
    v.set("start", Value::string(rp.spec.start));
    bool locked = false;
    for (const auto &e : lock->plugins)
      if (lock->version == 2 && e.name == rp.manifest.name && e.manifest == rp.manifest_hash) locked = true;
    v.set("locked", Value::boolean(locked));
    Value perms = Value::array();
    for (const auto &p : rp.manifest.permissions) perms.push(Value::string(p));
    v.set("permissions", std::move(perms));
    Value targets = Value::array();
    for (const auto &t : rp.manifest.targets) targets.push(Value::string(t.first));
    v.set("targets", std::move(targets));
    Value ops = Value::array();
    for (const auto &op : rp.ops.ops) ops.push(Value::string(op.op));
    v.set("operations", std::move(ops));
    arr.push(std::move(v));
  }
  if (json_out) {
    Value out = Value::object();
    out.set("plugins", std::move(arr));
    print_ok(out);
  } else {
    if (arr.items().empty()) std::printf("no plugins declared\n");
    for (const auto &v : arr.items()) {
      std::printf("%s %s (abi %lld) %s [%s]%s\n", v.get("name")->text().c_str(), v.get("version")->text().c_str(),
                  static_cast<long long>(v.get("abi")->as_int().value_or(0)), v.get("path")->text().c_str(),
                  v.get("start")->text().c_str(), v.get("locked")->as_bool() ? " locked" : " not locked");
      for (const auto &op : v.get("operations")->items()) std::printf("  %s\n", op.text().c_str());
    }
  }
  return 0;
}

int generate_cmd(const Args &a, bool json_out, const std::string &project, const Manifest &m) {
  if (a.positional.size() != 1)
    return report({"E_USAGE", "generate needs one plugin name", "", kUsage}, json_out);
  const std::string &name = a.positional[0];
  Error err;
  std::vector<ResolvedPlugin> resolved;
  if (!resolve_plugins(project, m, resolved, err, false)) return report(err, json_out);
  const ResolvedPlugin *rp = nullptr;
  for (const auto &x : resolved)
    if (x.manifest.name == name) rp = &x;
  if (!rp) return report({"E_NOT_FOUND", "plugin \"" + name + "\" is not declared in tureen.json", "", kConfig}, json_out);
  std::string out_dir = a.get("--out").value_or(rp->package_dir);
  std::string api = a.get("--api").value_or("@tureen/api");
  std::string ts = generate_ts(rp->manifest, rp->ops, api);
  std::string md = generate_md(rp->manifest, rp->ops);
  std::string ts_path = join_path(join_path(out_dir, "js"), "index.ts");
  std::string md_path = join_path(out_dir, rp->manifest.name + ".md");
  if (!write_text_file(ts_path, ts) || !write_text_file(md_path, md))
    return report({"E_IO", "cannot write generated binding or docs", "", kFailure}, json_out);
  if (json_out) {
    Value out = Value::object();
    out.set("typescript", Value::string(ts_path));
    out.set("docs", Value::string(md_path));
    print_ok(out);
  } else {
    std::printf("generated %s\n", ts_path.c_str());
    std::printf("generated %s\n", md_path.c_str());
  }
  return 0;
}

}  // namespace

int plugin_main(const std::vector<std::string> &argv) {
  std::string perr;
  bool json_out = false;
  for (const auto &x : argv) json_out = json_out || x == "--json";
  if (argv.empty()) {
    std::fputs(kPluginHelp, stderr);
    return kUsage;
  }
  if (argv[0] == "--help" || argv[0] == "-h") {
    std::fputs(kPluginHelp, stdout);
    return 0;
  }
  std::string sub = argv[0];
  std::vector<std::string> rest(argv.begin() + 1, argv.end());
  auto a = parse_args(rest, {"--json", "--help"}, {"--project", "--out", "--api"}, perr);
  if (!a) return report({"E_USAGE", perr, "", kUsage}, json_out);
  if (a->has("--help")) {
    std::fputs(kPluginHelp, stdout);
    return 0;
  }
  if (sub != "lock" && sub != "verify" && sub != "list" && sub != "generate")
    return report({"E_USAGE", "unknown plugin command \"" + sub + "\"", "run `tureen plugin --help`", kUsage}, json_out);
  std::string project;
  Manifest m;
  Error err;
  if (!read_project_manifest(*a, project, m, err)) return report(err, json_out);
  if (sub == "lock") return lock_cmd(*a, json_out, project, m);
  if (sub == "verify") return verify_cmd(*a, json_out, project, m);
  if (sub == "list") return list_cmd(*a, json_out, project, m);
  return generate_cmd(*a, json_out, project, m);
}

}  // namespace tureen::cli
