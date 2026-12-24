// Standard modules: configuration, profiles, registration and shared helpers.
#include "std_modules.h"

#include <algorithm>
#include <array>
#include <cctype>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <regex>
#include <system_error>

#include "ops.h"
#include "tureen/pal_modules.h"

namespace fs = std::filesystem;

namespace tureen {

namespace {

bool name_ok(std::string_view s, size_t max) {
  if (s.empty() || s.size() > max) return false;
  for (char c : s)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
          c == '.'))
      return false;
  return true;
}

bool text(const json::Value &v, const std::string &where, std::string &out, std::string &error, size_t max = 4096) {
  if (!v.is_string() || v.text().size() > max || v.text().find('\0') != std::string::npos) {
    error = where + ": expected a string of at most " + std::to_string(max) + " bytes";
    return false;
  }
  out = v.text();
  return true;
}

// A program candidate is an absolute path, a path under one of the three
// scope variables, or a bare name without separators (looked up in PATH).
bool program_candidate_ok(const std::string &s) {
  if (s.empty() || s.find('\0') != std::string::npos) return false;
  if (fs::u8path(s).is_absolute()) return true;
  for (const char *v : {"$EXEDIR", "$RESOURCE", "$APPDATA"}) {
    size_t n = std::strlen(v);
    if (s == v || (s.size() > n && s.compare(0, n, v) == 0 && s[n] == '/')) return true;
  }
  return s.find_first_of("/\\") == std::string::npos;
}

// Parses a literal, a typed value, or (at the top level only) a repeated
// group or a zero-or-one block. Groups and blocks cannot nest.
bool parse_arg_list(const json::Value &v, const std::string &w, bool top, std::vector<ModuleConfig::Arg> &out,
                    std::string &error) {
  if (!v.is_array() || v.items().size() > 64 || (!top && v.items().empty())) {
    error = w + ": expected an array of " + (top ? std::string("at most 64") : std::string("1 to 64")) + " items";
    return false;
  }
  for (size_t i = 0; i < v.items().size(); i++) {
    const json::Value &a = v.items()[i];
    std::string wa = w + "[" + std::to_string(i) + "]";
    ModuleConfig::Arg arg;
    if (a.is_string()) {
      if (!text(a, wa, arg.value, error)) return false;
    } else if (a.is_object()) {
      const json::Value *group = a.get("group"), *block = a.get("block");
      if (group || block) {
        if (!top) {
          error = wa + ": groups and blocks cannot nest";
          return false;
        }
        const char *kind = group ? "group" : "block";
        for (const auto &f : a.fields()) {
          bool ok = f.first == kind || f.first == "item" || (group && (f.first == "max" || f.first == "min")) ||
                    (block && f.first == "required");
          if (!ok) {
            error = wa + "." + f.first + ": unknown key";
            return false;
          }
        }
        std::string name;
        const json::Value &name_value = group ? *group : *block;
        if (!text(name_value, wa + "." + kind, name, error, 64) || !name_ok(name, 64)) {
          error = wa + "." + kind + ": groups and blocks are 1-64 characters of [A-Za-z0-9._-]";
          return false;
        }
        arg.kind = group ? ModuleConfig::Arg::Kind::Group : ModuleConfig::Arg::Kind::Block;
        arg.name = name;
        if (group) {
          size_t group_max = 128, group_min = 0;
          if (const json::Value *mx = a.get("max")) {
            auto n = mx->is_number() ? mx->as_int() : std::nullopt;
            if (!n || *n < 1 || *n > 128) {
              error = wa + ".max: expected an integer from 1 to 128";
              return false;
            }
            group_max = static_cast<size_t>(*n);
          }
          if (const json::Value *mn = a.get("min")) {
            auto n = mn->is_number() ? mn->as_int() : std::nullopt;
            if (!n || *n < 0 || *n > 128) {
              error = wa + ".min: expected an integer from 0 to 128";
              return false;
            }
            group_min = static_cast<size_t>(*n);
          }
          if (group_min > group_max) {
            error = wa + ".min: expected an integer from 0 to " + std::to_string(group_max);
            return false;
          }
          arg.max = group_max;
          arg.min = group_min;
        } else if (const json::Value *rq = a.get("required")) {
          if (!rq->is_bool()) {
            error = wa + ".required: expected a boolean";
            return false;
          }
          arg.required = rq->as_bool();
        }
        const json::Value *item = a.get("item");
        if (!item) {
          error = wa + ".item: required";
          return false;
        }
        if (!parse_arg_list(*item, wa + ".item", false, arg.item, error)) return false;
      } else if (a.fields().size() == 1) {
        const auto &kv = a.fields().front();
        if (kv.first == "enum") {
          arg.kind = ModuleConfig::Arg::Kind::Enum;
          if (!kv.second.is_array() || kv.second.items().empty() || kv.second.items().size() > 256) {
            error = wa + ".enum: expected 1 to 256 strings";
            return false;
          }
          for (const auto &e : kv.second.items()) {
            std::string s;
            if (!text(e, wa + ".enum", s, error)) return false;
            arg.values.push_back(s);
          }
        } else if (kv.first == "regex") {
          arg.kind = ModuleConfig::Arg::Kind::Regex;
          if (!text(kv.second, wa + ".regex", arg.value, error, 512)) return false;
          try {
            // Compile for validation only; invalid patterns throw.
            static_cast<void>(std::regex(arg.value, std::regex::ECMAScript));
          } catch (const std::regex_error &) {
            error = wa + ".regex: not a valid ECMAScript regular expression";
            return false;
          }
        } else if (kv.first == "path") {
          arg.kind = ModuleConfig::Arg::Kind::Path;
          std::string access;
          if (!text(kv.second, wa + ".path", access, error, 8)) return false;
          if (access != "read" && access != "write") {
            error = wa + ".path: expected \"read\" or \"write\"";
            return false;
          }
          arg.write = access == "write";
        } else {
          error = wa + ": expected a string, a group, a block or one of {\"enum\"}, {\"regex\"}, {\"path\"}";
          return false;
        }
      } else {
        error = wa + ": expected a string, a group, a block or one of {\"enum\"}, {\"regex\"}, {\"path\"}";
        return false;
      }
    } else {
      error = wa + ": expected a string, a group, a block or one of {\"enum\"}, {\"regex\"}, {\"path\"}";
      return false;
    }
    out.push_back(std::move(arg));
  }
  return true;
}

bool parse_command(const json::Value &v, const std::string &where, ModuleConfig::Command &c, std::string &error) {
  if (!v.is_object()) {
    error = where + ": expected an object";
    return false;
  }
  for (const auto &f : v.fields()) {
    std::string w = where + "." + f.first;
    if (f.first == "program") {
      auto add = [&](const json::Value &x, const std::string &wx) {
        std::string candidate;
        if (!text(x, wx, candidate, error)) return false;
        if (!program_candidate_ok(candidate)) {
          error = wx + ": expected an absolute path, $EXEDIR/$RESOURCE/$APPDATA/... or a program name without separators";
          return false;
        }
        c.programs.push_back(std::move(candidate));
        return true;
      };
      if (f.second.is_string()) {
        if (!add(f.second, w)) return false;
      } else if (f.second.is_array()) {
        if (f.second.items().empty() || f.second.items().size() > 16) {
          error = w + ": expected 1 to 16 program candidates";
          return false;
        }
        for (size_t i = 0; i < f.second.items().size(); i++)
          if (!add(f.second.items()[i], w + "[" + std::to_string(i) + "]")) return false;
      } else {
        error = w + ": expected a string or an array of 1 to 16 program candidates";
        return false;
      }
    } else if (f.first == "allowOverride") {
      if (!f.second.is_bool()) {
        error = w + ": expected a boolean";
        return false;
      }
      c.allow_override = f.second.as_bool();
    } else if (f.first == "args") {
      if (!parse_arg_list(f.second, w, true, c.args, error)) return false;
    } else if (f.first == "env") {
      if (!f.second.is_object() || f.second.fields().size() > 128) {
        error = w + ": expected an object of at most 128 strings";
        return false;
      }
      for (const auto &e : f.second.fields()) {
        std::string val;
        if (e.first.empty() || e.first.find_first_of("=\0", 0, 2) != std::string::npos) {
          error = w + "." + e.first + ": invalid variable name";
          return false;
        }
        if (!text(e.second, w + "." + e.first, val, error)) return false;
        c.env[e.first] = val;
      }
    } else if (f.first == "inheritEnv") {
      if (!f.second.is_array() || f.second.items().size() > 128) {
        error = w + ": expected an array of at most 128 names";
        return false;
      }
      for (const auto &e : f.second.items()) {
        std::string n;
        if (!text(e, w, n, error, 256) || n.empty() || n.find('=') != std::string::npos) {
          error = w + ": expected variable names";
          return false;
        }
        c.inherit_env.push_back(n);
      }
    } else if (f.first == "cwd") {
      if (!text(f.second, w, c.cwd, error) || !fs::u8path(c.cwd).is_absolute()) {
        error = w + ": expected an absolute path";
        return false;
      }
    } else if (f.first == "exclusive") {
      if (!f.second.is_array() || f.second.items().size() < 2 || f.second.items().size() > 8) {
        error = w + ": expected an array of 2 to 8 block names";
        return false;
      }
      for (const auto &e : f.second.items()) {
        std::string name;
        if (!text(e, w, name, error, 64) || !name_ok(name, 64)) {
          error = w + ": expected block names";
          return false;
        }
        for (const auto &other : c.exclusive)
          if (other == name) {
            error = w + ": duplicate \"" + name + "\"";
            return false;
          }
        c.exclusive.push_back(name);
      }
    } else {
      error = w + ": unknown key";
      return false;
    }
  }
  if (c.programs.empty()) {
    error = where + ".program: required";
    return false;
  }
  std::map<std::string, bool> blocks;
  for (const auto &a : c.args) {
    if (a.kind != ModuleConfig::Arg::Kind::Group && a.kind != ModuleConfig::Arg::Kind::Block) continue;
    if (!blocks.emplace(a.name, a.kind == ModuleConfig::Arg::Kind::Block).second) {
      error = where + ".args: duplicate group or block \"" + a.name + "\"";
      return false;
    }
  }
  for (const auto &name : c.exclusive) {
    auto it = blocks.find(name);
    if (it == blocks.end() || !it->second) {
      error = where + ".exclusive: \"" + name + "\" is not a declared block";
      return false;
    }
  }
  return true;
}

}  // namespace

std::optional<ModuleConfig> parse_module_config(const json::Value &modules, std::string &error) {
  ModuleConfig c;
  if (modules.is_null()) return c;
  if (!modules.is_object()) {
    error = "modules: expected an object";
    return std::nullopt;
  }
  for (const auto &m : modules.fields()) {
    std::string w = "modules." + m.first;
    if (m.first != "process" && m.first != "deeplink" && m.first != "updater") {
      error = w + ": unknown module setting (process, deeplink and updater take settings)";
      return std::nullopt;
    }
    if (!m.second.is_object()) {
      error = w + ": expected an object";
      return std::nullopt;
    }
    for (const auto &f : m.second.fields()) {
      std::string wf = w + "." + f.first;
      if (m.first == "process" && f.first == "commands") {
        if (!f.second.is_object() || f.second.fields().size() > 256) {
          error = wf + ": expected an object of at most 256 commands";
          return std::nullopt;
        }
        for (const auto &cmd : f.second.fields()) {
          if (!name_ok(cmd.first, 64)) {
            error = wf + "." + cmd.first + ": command names are 1-64 characters of [A-Za-z0-9._-]";
            return std::nullopt;
          }
          ModuleConfig::Command command;
          if (!parse_command(cmd.second, wf + "." + cmd.first, command, error)) return std::nullopt;
          c.commands[cmd.first] = std::move(command);
        }
      } else if (m.first == "deeplink" && f.first == "schemes") {
        if (!f.second.is_array() || f.second.items().size() > 16) {
          error = wf + ": expected an array of at most 16 schemes";
          return std::nullopt;
        }
        for (const auto &s : f.second.items()) {
          std::string scheme;
          if (!text(s, wf, scheme, error, 64)) return std::nullopt;
          for (char &ch : scheme) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));  // RFC 3986 3.1
          bool ok = !scheme.empty() && scheme[0] >= 'a' && scheme[0] <= 'z';
          for (char ch : scheme)
            ok = ok && ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '+' || ch == '-' || ch == '.');
          for (const char *r : {"http", "https", "file", "tureen", "javascript", "data", "about", "blob"})
            ok = ok && scheme != r;
          if (!ok) {
            error = wf + ": \"" + scheme + "\" is not a lowercase URL scheme an app may claim";
            return std::nullopt;
          }
          c.deeplink_schemes.push_back(scheme);
        }
      } else if (m.first == "deeplink" && f.first == "singleInstance") {
        if (!f.second.is_bool()) {
          error = wf + ": expected a boolean";
          return std::nullopt;
        }
        c.single_instance = f.second.as_bool();
      } else if (m.first == "updater" && f.first == "endpoint") {
        if (!text(f.second, wf, c.updater_endpoint, error, 2048)) return std::nullopt;
        const std::string &e = c.updater_endpoint;
        bool loopback = valid_dev_url(e);
        if (e.rfind("https://", 0) != 0 && !loopback) {
          error = wf + ": expected an https URL (http only on 127.0.0.1 or localhost, for tests)";
          return std::nullopt;
        }
      } else if (m.first == "updater" && f.first == "pubkeys") {
        if (!f.second.is_array() || f.second.items().empty() || f.second.items().size() > 8) {
          error = wf + ": expected 1 to 8 minisign public keys";
          return std::nullopt;
        }
        for (const auto &k : f.second.items()) {
          std::string key;
          if (!text(k, wf, key, error, 128)) return std::nullopt;
          c.updater_pubkeys.push_back(key);
        }
      } else {
        error = wf + ": unknown key";
        return std::nullopt;
      }
    }
  }
  if (!c.updater_endpoint.empty() && c.updater_pubkeys.empty()) {
    error = "modules.updater.pubkeys: required with an endpoint";
    return std::nullopt;
  }
  return c;
}

Profile parse_profile(std::string_view name) {
  if (name == "full") return Profile::Full;
  if (name == "standard") return Profile::Standard;
  return Profile::Minimal;
}

namespace {

// A URL with one of the declared schemes (compared without case, RFC 3986
// section 3.1), at most 8 KiB and without control characters.
bool is_deeplink(const ModuleConfig &c, const std::string &url) {
  if (url.size() > 8192) return false;
  for (char ch : url)
    if (static_cast<unsigned char>(ch) < 0x20 || ch == 0x7f) return false;
  for (const auto &s : c.deeplink_schemes) {
    if (url.size() <= s.size() + 1 || url[s.size()] != ':') continue;
    bool same = true;
    for (size_t i = 0; i < s.size(); i++)
      same = same && std::tolower(static_cast<unsigned char>(url[i])) == s[i];
    if (same) return true;
  }
  return false;
}

}  // namespace

std::vector<std::string> deeplinks_from_args(int argc, char **argv, const ModuleConfig &c) {
  std::vector<std::string> out;
  if (argc <= 1) return out;
  auto args = mod::abi_strings(argv, static_cast<size_t>(argc));
  if (!args) return out;
  for (size_t i = 1; i < args->size() && out.size() < 16; ++i) {
    const char *arg = safety::at(*args, i);
    if (arg && is_deeplink(c, arg)) out.emplace_back(arg);
  }
  return out;
}

void deliver_deeplink(Runtime &rt, StdContext &ctx, const std::string &url) {
  if (!is_deeplink(ctx.config, url)) return;
  json::Value p = json::Value::object();
  p.set("url", json::Value::string(url));
  // Only windows that may read deep links get the event.
  for (const auto &w : rt.windows())
    if (rt.check_scope(w.id, "deeplink:read", "deeplink", "value", url).allowed) rt.emit(w.id, "deeplink.open", p, true);
}

bool claim_single_instance(Runtime &rt, StdContext &ctx) {
  if (!ctx.config.single_instance) return false;
  struct Target {
    Runtime *rt;
    StdContext *ctx;
    std::weak_ptr<void> lifetime;
  };
  static Target target;
  std::vector<const char *> urls;
  for (const auto &u : ctx.deeplinks) urls.push_back(u.c_str());
  int r = tureen_pal_single_instance(
      ctx.app.id.c_str(), urls.data(), urls.size(),
      [](void *p, const char *const *list, size_t n) {
        auto *t = static_cast<Target *>(p);
        if (t->lifetime.expired()) return;
        auto entries = mod::abi_strings(list, std::min<size_t>(n, 16));
        if (!entries) return;
        for (const char *url : *entries)
          if (url) deliver_deeplink(*t->rt, *t->ctx, url);
      },
      &target);
  if (r == 0) target = {&rt, &ctx, rt.lifetime()};
  return r == 1;
}

namespace mod {
bool valid_utf8_bytes(std::string_view s) {
  size_t i = 0;
  while (i < s.size()) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 0x80) {
      i++;
      continue;
    }
    size_t n = (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : 0;
    if (n == 0 || i + n >= s.size()) return false;
    uint32_t cp = n == 1 ? c & 0x1f : n == 2 ? c & 0x0f : c & 0x07;
    for (size_t k = 1; k <= n; k++) {
      unsigned char d = static_cast<unsigned char>(s[i + k]);
      if ((d >> 6) != 2) return false;
      cp = (cp << 6) | (d & 0x3f);
    }
    if ((n == 1 && cp < 0x80) || (n == 2 && cp < 0x800) || (n == 3 && (cp < 0x10000 || cp > 0x10ffff)) ||
        (cp >= 0xd800 && cp <= 0xdfff))
      return false;
    i += n + 1;
  }
  return true;
}

std::optional<std::string> resolve_path(const std::string &p) {
  if (p.find('\0') != std::string::npos) return std::nullopt;
#if !defined(_WIN32)
  // The portable policy treats backslashes as separators. POSIX does not.
  if (p.find('\\') != std::string::npos) return std::nullopt;
#endif
  fs::path path = fs::u8path(p);
  if (!path.is_absolute()) return std::nullopt;
  std::error_code ec;
  fs::path c = fs::weakly_canonical(path, ec);
  if (ec) return std::nullopt;
#if !defined(_WIN32)
  if (c.native().find('\\') != std::string::npos) return std::nullopt;
#endif
  return c.u8string();
}

bool allow_path(Runtime &rt, Request &r, const char *permission, const std::string &resolved) {
  policy::Decision d = rt.check_scope(r.window_id, permission, "fs", "path", resolved);
  if (d.allowed) return true;
  r.responder.respond(rt.denied(d));
  return false;
}

Result io_error(const std::string &what, int err) {
  const char *c = code::kIo;
  if (err == ENOENT || err == ENOTDIR) c = code::kNotFound;
  if (err == EEXIST) c = code::kAlreadyExists;
  if (err == EACCES || err == EPERM) c = code::kPermissionDenied;
  if (err == ELOOP) c = code::kPermissionDenied;
  json::Value d = json::Value::object();
  d.set("reason", json::Value::string(err == ELOOP ? "symlink" : "os-error"));
  d.set("errno", json::Value::number(err));
  return Result::error(c, what + ": " + std::strerror(err), std::move(d));
}

safety::Mutex &log_mutex() {
  static safety::Mutex mu;
  return mu;
}

std::string log_timestamp() {
  auto now = std::chrono::system_clock::now();
  std::time_t t = std::chrono::system_clock::to_time_t(now);
  int ms = static_cast<int>(
      std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000);
  std::tm tm{};
#if defined(_WIN32)
  gmtime_s(&tm, &t);
#else
  gmtime_r(&t, &tm);
#endif
  std::array<char, 64> ts{};
  std::snprintf(ts.data(), ts.size(), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                tm.tm_hour, tm.tm_min, tm.tm_sec, ms);
  return ts.data();
}

void app_log(const StdContext &ctx, const char *level, const std::string &message, json::Value fields) {
  std::string text = message.size() > 4096 ? message.substr(0, 4096) : message;
  json::Value o = json::Value::object();
  o.set("ts", json::Value::string(log_timestamp()));
  o.set("level", json::Value::string(level));
  o.set("message", json::Value::string(std::move(text)));
  if (fields.is_object() && !fields.fields().empty()) o.set("fields", std::move(fields));
  std::string line = json::write(o) + "\n";
  if (line.size() > (1u << 20)) return;  // a record never grows past 1 MiB
  std::fwrite(line.data(), 1, line.size(), stderr);
  if (ctx.dirs.app_log.empty()) return;
  safety::MutexLock lock(log_mutex());
  std::error_code ec;
  fs::path dir = fs::u8path(ctx.dirs.app_log);
  fs::create_directories(dir, ec);
  fs::path file = dir / "app.log";
  auto size = fs::file_size(file, ec);
  if (!ec && size + line.size() > (4u << 20)) {
    fs::path old = file;
    old += ".1";
    fs::rename(file, old, ec);
  }
  std::ofstream out(file, std::ios::binary | std::ios::app);
  if (out) out.write(line.data(), static_cast<std::streamsize>(line.size()));
}

}  // namespace mod

void register_std_modules(Runtime &rt, StdContext &ctx, Profile profile) {
  if (profile == Profile::Minimal) return;
  mod::register_fs(rt, ctx);
  mod::register_desktop(rt, ctx, profile);
  if (profile != Profile::Full) return;
  mod::register_store(rt, ctx);
  mod::register_log(rt, ctx);
  mod::register_process(rt, ctx);
  mod::register_http(rt, ctx);
  mod::register_updater(rt, ctx);
}

}  // namespace tureen
