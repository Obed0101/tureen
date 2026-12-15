// `tureen permissions list|explain`.
#include "permissions.h"

#include <cstdio>
#include <cstring>
#include <cerrno>
#include <optional>
#include "common.h"

#include "app_dirs.h"
#include "json.h"
#include "manifest.h"
#include "ops.h"
#include "policy.h"
#if defined(TUREEN_DIST)
#include "plugin.h"
#endif

namespace tureen::cli {

namespace {

const char *kHelp =
    "Usage:\n"
    "  tureen permissions list [--config <tureen.json>] [--json]\n"
    "  tureen permissions explain <operation> [options]\n\n"
    "Options for explain:\n"
    "  --config <file>     tureen.json to read (default: ./tureen.json)\n"
    "  --window <label>    calling window (default: main)\n"
    "  --origin <origin>   calling origin (default: tureen://app)\n"
    "  --platform <name>   linux, windows, macos, android or ios (default: this host)\n"
    "  --args <json>       call arguments, checked against the operation's schema\n"
    "  --var NAME=VALUE    scope variable, for example --var APPDATA=/data/app\n"
    "                      (default: this user's directories for the app id)\n"
    "  --json              print the decision as JSON\n\n"
    "Exit codes: 0 allowed, 1 denied or invalid arguments, 2 usage error, 3 configuration error.\n";

struct Options {
  std::string config = "tureen.json";
  bool config_given = false;
  std::string window = "main";
  std::string origin = "tureen://app";
  std::string platform;
  std::string args = "{}";
  std::vector<std::pair<std::string, std::string>> vars;
  bool json = false;
  std::vector<std::string> positional;
};

int usage_error(const std::string &msg) {
  std::fprintf(stderr, "tureen permissions: %s\n\n%s", msg.c_str(), kHelp);
  return 2;
}

std::optional<Options> parse_options(const std::vector<std::string> &a, int &code) {
  Options o;
  for (size_t i = 0; i < a.size(); i++) {
    const std::string &k = a[i];
    auto value = [&](std::string &out) {
      if (i + 1 >= a.size()) return false;
      out = a[++i];
      return true;
    };
    bool ok = true;
    if (k == "--help" || k == "-h") {
      std::fputs(kHelp, stdout);
      code = 0;
      return std::nullopt;
    } else if (k == "--json") {
      o.json = true;
    } else if (k == "--config") {
      ok = value(o.config);
      o.config_given = true;
    } else if (k == "--window") {
      ok = value(o.window);
    } else if (k == "--origin") {
      ok = value(o.origin);
    } else if (k == "--platform") {
      ok = value(o.platform);
    } else if (k == "--args") {
      ok = value(o.args);
    } else if (k == "--var") {
      std::string v;
      ok = value(v);
      size_t eq = v.find('=');
      if (ok && (eq == std::string::npos || eq == 0)) {
        code = usage_error("--var expects NAME=VALUE");
        return std::nullopt;
      }
      if (ok) o.vars.push_back({"$" + v.substr(v[0] == '$' ? 1 : 0, eq - (v[0] == '$' ? 1 : 0)), v.substr(eq + 1)});
    } else if (k.rfind("--", 0) == 0) {
      code = usage_error("unknown option " + k);
      return std::nullopt;
    } else {
      o.positional.push_back(k);
    }
    if (!ok) {
      code = usage_error(k + " needs a value");
      return std::nullopt;
    }
  }
  return o;
}

std::optional<Manifest> load_manifest(const Options &o, bool required, int &code) {
  errno = 0;
  auto text = read_file(o.config, 4u << 20);
  if (!text) {
    if (!required && !o.config_given && errno == ENOENT) return Manifest{};
    std::fprintf(stderr, "tureen permissions: cannot read %s\n", o.config.c_str());
    code = 3;
    return std::nullopt;
  }
  std::string error;
  auto m = parse_manifest(*text, error);
  if (!m) {
    std::fprintf(stderr, "tureen permissions: %s: %s\n", o.config.c_str(), error.c_str());
    code = 3;
  }
  return m;
}

bool valid_platform(const std::string &p) {
  return p == "linux" || p == "windows" || p == "macos" || p == "android" || p == "ios";
}

uint32_t platform_flag(const std::string &p) {
  if (p == "linux") return ops::kLinux;
  if (p == "windows") return ops::kWindows;
  if (p == "macos") return ops::kMacos;
  if (p == "android") return ops::kAndroid;
  return ops::kIos;
}

void print_json(const json::Value &v) { std::printf("%s\n", json::write(v).c_str()); }

int list(const Options &o) {
  int code = 0;
  auto m = load_manifest(o, false, code);
  if (!m) return code;
  struct PermRow {
    std::string name, module, description, origin;
    std::vector<std::string> ops;
  };
  std::vector<PermRow> rows;
  for (size_t i = 0; i < ops::kPermissionCount; i++) {
    const ops::PermissionSpec &p = ops::kPermissions[i];
    PermRow row{p.name, p.module, p.description, "core", {}};
    for (size_t k = 0; k < ops::kOpCount; k++)
      if (std::strcmp(ops::kOps[k].permission, p.name) == 0) row.ops.push_back(ops::kOps[k].op);
    rows.push_back(std::move(row));
  }
#if defined(TUREEN_DIST)
  PluginCatalog cat;
  if (!m->plugins.empty() || o.config_given) {
    std::string dir = ".";
    size_t slash = o.config.find_last_of("/\\");
    if (slash != std::string::npos) dir = o.config.substr(0, slash);
    Error pe;
    if (!load_plugin_catalog(dir, *m, cat, pe, false)) {
      std::fprintf(stderr, "tureen permissions: %s\n", pe.message.c_str());
      return 3;
    }
    for (const auto &rp : cat.resolved) {
      std::map<std::string, std::vector<std::string>> by_perm;
      for (const auto &op : rp.ops.ops) by_perm[op.permission].push_back(op.op);
      for (const auto &p : rp.ops.permissions)
        rows.push_back({p.first, rp.manifest.name, p.second, "plugin:" + rp.manifest.name, by_perm[p.first]});
    }
  }
#endif
  json::Value out = json::Value::array();
  for (const auto &p : rows) {
    json::Value e = json::Value::object();
    e.set("permission", json::Value::string(p.name));
    e.set("module", json::Value::string(p.module));
    e.set("description", json::Value::string(p.description));
    e.set("origin", json::Value::string(p.origin));
    json::Value opsv = json::Value::array();
    for (const auto &op : p.ops) opsv.push(json::Value::string(op));
    e.set("operations", std::move(opsv));
    json::Value granted = json::Value::array();
    for (const auto &c : m->capabilities) {
      bool grants = false, denies = false;
      std::string mod_all = p.module + ":*";
      for (const auto &g : c.permissions) grants |= g == p.name || g == mod_all;
      for (const auto &d : c.deny) denies |= d == p.name || d == mod_all;
      if (grants || denies) {
        json::Value g = json::Value::object();
        g.set("capability", json::Value::string(c.id));
        g.set("effect", json::Value::string(denies ? "deny" : "grant"));
        json::Value w = json::Value::array();
        for (const auto &x : c.windows) w.push(json::Value::string(x));
        g.set("windows", std::move(w));
        granted.push(std::move(g));
      }
    }
    e.set("capabilities", std::move(granted));
    out.push(std::move(e));
  }
  if (o.json) {
    print_json(out);
    return 0;
  }
  for (const auto &e : out.items()) {
    std::printf("%s  %s\n", e.get("permission")->text().c_str(), e.get("description")->text().c_str());
    std::string opsl;
    for (const auto &x : e.get("operations")->items()) opsl += (opsl.empty() ? "" : ", ") + x.text();
    std::printf("    operations: %s\n", opsl.c_str());
    for (const auto &g : e.get("capabilities")->items()) {
      std::string w;
      for (const auto &x : g.get("windows")->items()) w += (w.empty() ? "" : ", ") + x.text();
      std::printf("    %s by capability \"%s\" (windows: %s)\n", g.get("effect")->text() == "deny" ? "denied" : "granted",
                  g.get("capability")->text().c_str(), w.c_str());
    }
  }
  return 0;
}

int explain(const Options &o) {
  if (o.positional.size() != 1) return usage_error("explain needs exactly one operation name");
  const std::string &name = o.positional[0];
  const ops::OpSpec *spec = ops::find(name);
  std::string origin = "core";
  int code = 0;
  auto m = load_manifest(o, true, code);
  if (!m) return code;
#if defined(TUREEN_DIST)
  PluginCatalog cat;
  if (!m->plugins.empty() || !spec) {
    std::string dir = ".";
    size_t slash = o.config.find_last_of("/\\");
    if (slash != std::string::npos) dir = o.config.substr(0, slash);
    Error pe;
    if (!load_plugin_catalog(dir, *m, cat, pe, false)) {
      std::fprintf(stderr, "tureen permissions: %s\n", pe.message.c_str());
      return 3;
    }
    if (const auto *pe = cat.find(name)) {
      spec = &pe->spec;
      origin = "plugin:" + std::string(spec->module);
    }
  }
#endif
  if (!spec) {
    std::fprintf(stderr,
                 "tureen permissions: \"%s\" is not a registered operation. Operations that an app registers "
                 "itself need no permission.\n",
                 name.c_str());
    return 2;
  }
  std::string platform = o.platform.empty() ? ops::platform_name(ops::current_platform()) : o.platform;
  if (!valid_platform(platform)) return usage_error("unknown platform \"" + platform + "\"");
  if (!ops::check_format("window-label", o.window)) return usage_error("bad window label \"" + o.window + "\"");
  auto args = json::parse(o.args);
  if (!args.ok() || !args.value.is_object()) return usage_error("--args must be a JSON object");

  policy::Policy p;
  p.capabilities = m->capabilities;
  p.variables = scope_variables(resolve_app_dirs(m->app.id));
  for (const auto &v : o.vars) p.variables[v.first] = v.second;
  p.case_insensitive_paths = platform == "windows" || platform == "macos";

  json::Value out = json::Value::object();
  out.set("op", json::Value::string(name));
  out.set("operationOrigin", json::Value::string(origin));
  out.set("window", json::Value::string(o.window));
  out.set("origin", json::Value::string(o.origin));
  out.set("platform", json::Value::string(platform));

  policy::Decision d;
  std::optional<std::string> invalid;
  bool supported = (spec->platforms & platform_flag(platform)) != 0;
  if (!supported) {
    d.reason = policy::reason::kUnsupportedPlatform;
    d.permission = spec->permission;
    d.trace.push_back("denied: " + name + " is not available on " + platform);
  } else {
    // Same order as the runtime: permission, arguments, scope.
    policy::Request r;
    r.window = o.window;
    r.origin = o.origin;
    r.platform = platform;
    r.permission = spec->permission;
    d = policy::decide(p, r);
    if (d.allowed) {
      invalid = ops::validate(*spec->params, args.value);
      if (!invalid && spec->scope.name) {
        r.scope = &spec->scope;
        r.args = &args.value;
        if (std::strcmp(spec->scope.name, "window") == 0) r.scope_default = o.window;
        d = policy::decide(p, r);
      }
    }
  }
  bool allowed = d.allowed && !invalid;
  if (invalid) {
    d.allowed = false;
    d.reason = "invalid-arguments";
  }
  json::Value dj = d.to_json(true);
  if (invalid) dj.set("error", json::Value::string(*invalid));
  out.set("decision", std::move(dj));
  if (o.json) {
    print_json(out);
  } else {
    std::printf("%s from window \"%s\" (%s, %s): %s\n", name.c_str(), o.window.c_str(), o.origin.c_str(),
                platform.c_str(), allowed ? "ALLOWED" : "DENIED");
    std::printf("  operation origin: %s\n", origin.c_str());
    std::printf("  permission: %s\n", d.permission.empty() ? "(none)" : d.permission.c_str());
    std::printf("  reason:     %s\n", invalid ? "invalid-arguments" : d.reason.c_str());
    if (invalid) std::printf("  error:      %s\n", invalid->c_str());
    if (!d.capability.empty()) std::printf("  capability: %s\n", d.capability.c_str());
    if (!d.rule.empty()) std::printf("  rule:       %s\n", d.rule.c_str());
    if (!d.value.empty()) std::printf("  value:      %s\n", d.value.c_str());
    std::printf("trace:\n");
    for (const auto &t : d.trace) std::printf("  - %s\n", t.c_str());
  }
  return allowed ? 0 : 1;
}

}  // namespace

int permissions_main(const std::vector<std::string> &args) {
  if (args.empty()) return usage_error("missing subcommand");
  int code = 2;
  auto o = parse_options({args.begin() + 1, args.end()}, code);
  if (args[0] == "--help" || args[0] == "-h") {
    std::fputs(kHelp, stdout);
    return 0;
  }
  if (!o) return code;
  if (args[0] == "list") {
    if (!o->positional.empty()) return usage_error("list takes no arguments");
    return list(*o);
  }
  if (args[0] == "explain") return explain(*o);
  return usage_error("unknown subcommand \"" + args[0] + "\"");
}

}  // namespace tureen::cli
