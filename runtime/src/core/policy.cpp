// Capability, permission and scope engine. See policy.h for the rules.
#include "policy.h"

#include <algorithm>
#include <cctype>

namespace tureen::policy {

// ---- glob -----------------------------------------------------------------------------

namespace {

enum class Tok : uint8_t { Lit, One, Star, GlobStar, GlobStarSep };

struct Token {
  Tok t;
  char c;
};

std::vector<Token> tokenize(std::string_view p, char sep) {
  std::vector<Token> out;
  for (size_t i = 0; i < p.size(); i++) {
    char c = p[i];
    if (c == '*') {
      if (i + 1 < p.size() && p[i + 1] == '*') {
        i++;
        if (sep && i + 1 < p.size() && p[i + 1] == sep) {
          i++;
          out.push_back({Tok::GlobStarSep, 0});
        } else {
          out.push_back({Tok::GlobStar, 0});
        }
      } else {
        out.push_back({sep ? Tok::Star : Tok::GlobStar, 0});
      }
    } else if (c == '?') {
      out.push_back({Tok::One, 0});
    } else {
      out.push_back({Tok::Lit, c});
    }
  }
  return out;
}

char fold(char c, bool ci) { return ci ? static_cast<char>(std::tolower(static_cast<unsigned char>(c))) : c; }

}  // namespace

bool glob_match(std::string_view pattern, std::string_view text, char sep, bool ci) {
  std::vector<Token> toks = tokenize(pattern, sep);
  const size_t m = toks.size(), n = text.size();
  // ok[i][j]: tokens i.. match text j..; computed backwards, O(m * n).
  std::vector<unsigned char> next(n + 1, 0), cur(n + 1, 0);
  next[n] = 1;  // i == m
  for (size_t ii = m; ii-- > 0;) {
    const Token &tk = toks[ii];
    cur[n] = next[n] && (tk.t == Tok::Star || tk.t == Tok::GlobStar || tk.t == Tok::GlobStarSep);
    bool sep_then_rest = false;  // GlobStarSep: some k >= j has text[k] == sep and next[k + 1]
    for (size_t j = n; j-- > 0;) {
      char c = text[j];
      bool v = false;
      switch (tk.t) {
        case Tok::Lit: v = fold(c, ci) == fold(tk.c, ci) && next[j + 1]; break;
        case Tok::One: v = (!sep || c != sep) && next[j + 1]; break;
        case Tok::Star: v = next[j] || ((c != sep) && cur[j + 1]); break;
        case Tok::GlobStar: v = next[j] || cur[j + 1]; break;
        case Tok::GlobStarSep:
          // Zero directories, or any text that ends in the separator.
          sep_then_rest = sep_then_rest || (c == sep && next[j + 1]);
          v = next[j] || sep_then_rest;
          break;
      }
      cur[j] = v;
    }
    std::swap(cur, next);
  }
  return next[0] != 0;
}

std::optional<std::string> normalize_scope_path(std::string_view path) {
  std::string p(path);
  std::replace(p.begin(), p.end(), '\\', '/');
  if (p.find('\0') != std::string::npos) return std::nullopt;
  std::string prefix;
  size_t i = 0;
  if (p.size() >= 3 && std::isalpha(static_cast<unsigned char>(p[0])) && p[1] == ':' && p[2] == '/') {
    prefix = p.substr(0, 2);  // drive letter
    i = 2;
  } else if (p.rfind("//", 0) == 0) {
    // UNC: "//server/share/...". Device paths ("//?/", "//./") and a missing
    // or dot server name are refused, so that no normalization can produce
    // a device path ("///?/x" would otherwise become "//?/x").
    size_t end = p.find('/', 2);
    const auto server = std::string_view(p).substr(2, (end == std::string::npos ? p.size() : end) - 2);
    if (server.empty() || server == "." || server == ".." || server == "?") return std::nullopt;
    prefix = "/";  // keep one extra leading slash
    i = 1;
  } else if (p.empty() || p[0] != '/') {
    return std::nullopt;
  }
  std::string out = prefix;
  while (i < p.size()) {
    size_t j = p.find('/', i + 1);
    if (j == std::string::npos) j = p.size();
    const auto seg = std::string_view(p).substr(i + 1, j - i - 1);
    if (seg == "..") return std::nullopt;
    if (!seg.empty() && seg != ".") {
      out.push_back('/');
      out.append(seg);
    }
    i = j;
  }
  if (out.empty() || out == prefix) out += "/";
  return out;
}

namespace {
size_t var_name_length(std::string_view pattern) {
  size_t end = 1;
  while (end < pattern.size() && (std::isalnum(static_cast<unsigned char>(pattern[end])) || pattern[end] == '_')) end++;
  return end;
}
}  // namespace

std::optional<std::string> expand(const Policy &p, std::string_view pattern) {
  if (pattern.empty() || pattern[0] != '$') return std::string(pattern);
  size_t end = var_name_length(pattern);
  auto it = p.variables.find(std::string(pattern.substr(0, end)));
  if (it == p.variables.end()) return std::nullopt;
  std::string v = it->second;
  std::replace(v.begin(), v.end(), '\\', '/');
  while (v.size() > 1 && v.back() == '/') v.pop_back();
  return v + std::string(pattern.substr(end));
}

bool scope_pattern_match(const Policy &p, std::string_view pattern, std::string_view text, char sep, bool ci) {
  if (pattern.empty() || pattern[0] != '$') return glob_match(pattern, text, sep, ci);
  auto full = expand(p, pattern);
  if (!full) return false;
  // The expanded variable is literal text: compare it, then glob the rest.
  size_t lit = full->size() - (pattern.size() - var_name_length(pattern));
  if (text.size() < lit) return false;
  for (size_t i = 0; i < lit; i++)
    if (fold(text[i], ci) != fold((*full)[i], ci)) return false;
  return glob_match(std::string_view(*full).substr(lit), text.substr(lit), sep, ci);
}

// ---- decisions ------------------------------------------------------------------------

namespace {

bool list_matches(const std::vector<std::string> &patterns, std::string_view value) {
  for (const auto &pat : patterns)
    if (pat == "*" || glob_match(pat, value, 0)) return true;
  return false;
}

bool permission_matches(const std::string &rule, std::string_view perm) {
  if (rule == perm) return true;
  // "module:*" grants every permission of the module.
  if (rule.size() > 2 && rule.compare(rule.size() - 2, 2, ":*") == 0)
    return perm.size() > rule.size() - 1 && perm.substr(0, rule.size() - 1) == std::string_view(rule).substr(0, rule.size() - 1);
  return false;
}

bool grants(const Capability &c, std::string_view perm) {
  for (const auto &r : c.permissions)
    if (permission_matches(r, perm)) return true;
  return false;
}

bool denies(const Capability &c, std::string_view perm) {
  for (const auto &r : c.deny)
    if (permission_matches(r, perm)) return true;
  return false;
}

std::string join(const std::vector<std::string> &v) {
  std::string s = "[";
  for (size_t i = 0; i < v.size(); i++) s += (i ? ", " : "") + v[i];
  return s + "]";
}

const std::vector<std::string> kDefaultOrigins = {"tureen://app"};

}  // namespace

Decision decide(const Policy &p, const Request &r) {
  Decision d;
  d.permission = std::string(r.permission);
  auto deny = [&](const char *why, std::string msg) {
    d.allowed = false;
    d.reason = why;
    d.trace.push_back("denied: " + msg);
    return d;
  };
  d.trace.push_back("request: window \"" + std::string(r.window) + "\", origin \"" + std::string(r.origin) +
                    "\", permission \"" + std::string(r.permission) + "\"");
  if (r.permission.empty()) {
    d.allowed = true;
    d.reason = reason::kNoPermission;
    d.trace.push_back("allowed: the operation requires no permission");
    return d;
  }

  std::vector<const Capability *> applicable;
  for (const auto &c : p.capabilities) {
    const auto &origins = c.origins.empty() ? kDefaultOrigins : c.origins;
    if (!list_matches(c.windows, r.window)) {
      d.trace.push_back("capability \"" + c.id + "\": skipped, window not in " + join(c.windows));
    } else if (!list_matches(origins, r.origin)) {
      d.trace.push_back("capability \"" + c.id + "\": skipped, origin not in " + join(origins));
    } else if (!c.platforms.empty() &&
               std::find(c.platforms.begin(), c.platforms.end(), std::string(r.platform)) == c.platforms.end()) {
      d.trace.push_back("capability \"" + c.id + "\": skipped, platform not in " + join(c.platforms));
    } else {
      applicable.push_back(&c);
    }
  }

  for (const Capability *c : applicable)
    if (denies(*c, r.permission)) {
      d.capability = c->id;
      return deny(reason::kDenied, "capability \"" + c->id + "\" denies \"" + std::string(r.permission) + "\"");
    }

  std::vector<const Capability *> granting;
  for (const Capability *c : applicable) {
    if (c->session) continue;
    if (grants(*c, r.permission)) {
      granting.push_back(c);
      d.trace.push_back("capability \"" + c->id + "\": grants \"" + std::string(r.permission) + "\"");
    } else {
      d.trace.push_back("capability \"" + c->id + "\": applies but does not grant \"" + std::string(r.permission) +
                        "\"");
    }
  }
  if (granting.empty())
    return deny(reason::kNoCapability, "no capability for this window and origin grants \"" +
                                           std::string(r.permission) + "\"");
  d.capability = granting.front()->id;

  const ops::ScopeSpec *s = r.scope;
  if (s && s->name) {
    const json::Value *v = r.args ? r.args->get(s->param) : nullptr;
    if (!v && r.scope_default.empty()) {
      if (s->required) return deny(reason::kBadScopeValue, std::string("scope parameter \"") + s->param + "\" missing");
      d.trace.push_back(std::string("scope \"") + s->name + "\": parameter \"" + s->param + "\" absent, not checked");
    } else {
      if (v && !v->is_string())
        return deny(reason::kBadScopeValue, std::string("scope parameter \"") + s->param + "\" is not a string");
      std::string value = v ? v->text() : std::string(r.scope_default);
      if (!v)
        d.trace.push_back(std::string("scope \"") + s->name + "\": parameter \"" + s->param + "\" absent, using \"" +
                          value + "\"");
      std::string kind = s->kind ? s->kind : "value";
      if (r.subtree && kind != "path") return deny(reason::kBadScopeValue, "a subtree needs a path scope");
      char sep = 0;
      bool ci = false;
      if (kind == "path") {
        auto n = normalize_scope_path(value);
        if (!n) {
          d.value = value;
          return deny(reason::kBadScopeValue, "path \"" + value + "\" is not absolute or contains \"..\"");
        }
        value = *n;
        sep = '/';
        ci = p.case_insensitive_paths;
      } else if (kind == "url") {
        sep = '/';
      }
      d.value = value;
      d.trace.push_back(std::string("scope \"") + s->name + "\" (" + kind + "): checking \"" + value + "\"");
      auto match = [&](const std::string &pat) {
        // A wildcard in an authority must never consume query or fragment
        // bytes to complete a hostname. Keep path matching case-sensitive.
        auto scheme = pat.find("://");
        if (kind == "url" && scheme != pat.npos && pat[0] != '$') {
          auto vs = value.find("://");
          if (vs == value.npos) return false;
          auto end = value.find_first_of("/?#", vs + 3);
          auto pend = pat.find_first_of("/#", scheme + 3);
          auto host_pattern = std::string_view(pat).substr(0, pend);
          auto host = std::string_view(value).substr(0, end);
          if (!glob_match(host_pattern, host, '/', true)) {
            // A literal origin may include a query without an intervening slash.
            host_pattern = host_pattern.substr(0, host_pattern.find('?'));
            if (end == value.npos || value[end] != '?' || host_pattern.find('*') != host_pattern.npos ||
                !glob_match(host_pattern, host, '/', true)) return false;
          }
          std::string normalized = value, pattern = pat;
          for (size_t i = 0; i < host.size(); ++i) normalized[i] = fold(normalized[i], true);
          for (size_t i = 0; i < host_pattern.size(); ++i) pattern[i] = fold(pattern[i], true);
          return glob_match(pattern, normalized, '/');
        }
        return kind == "value" ? glob_match(pat, value, 0) : scope_pattern_match(p, pat, value, sep, ci);
      };
      auto possible_descendant = [&](const std::string &pat) {
        if (!r.subtree) return false;
        auto expanded = expand(p, pat);
        if (!expanded) return false;
        auto prefix = expanded->substr(0, expanded->find_first_of("*?"));
        std::string root = value.back() == '/' ? value : value + "/";
        if (prefix == *expanded && prefix.size() < root.size()) return false;
        for (size_t i = 0; i < (std::min)(prefix.size(), root.size()); ++i)
          if (fold(prefix[i], ci) != fold(root[i], ci)) return false;
        return true;  // cannot prove that this deny is disjoint from the tree
      };
      const bool accept_fs_read = kind == "path" && (s->grant_flags & ops::kGrantFsRead);
      const bool accept_fs_write = kind == "path" && (s->grant_flags & ops::kGrantFsWrite);
      for (const Capability *c : applicable) {
        auto it = c->scopes.find(s->name);
        if (it != c->scopes.end()) {
          for (const auto &pat : it->second.deny)
            if (match(pat) || possible_descendant(pat) ||
                (kind == "url" && scope_pattern_match(p, pat, value, '/', false))) {
              d.capability = c->id;
              d.rule = pat;
              return deny(reason::kScopeDenied, "deny rule \"" + pat + "\" of capability \"" + c->id + "\" matches");
            }
        }
        if (accept_fs_read || accept_fs_write) {
          // Deny wins across the accepted fs permissions and their scope rules.
          if (accept_fs_read && denies(*c, "fs:read"))
            return deny(reason::kDenied, "capability \"" + c->id + "\" denies \"fs:read\"");
          if (accept_fs_write && denies(*c, "fs:write"))
            return deny(reason::kDenied, "capability \"" + c->id + "\" denies \"fs:write\"");
          auto fs = c->scopes.find("fs");
          if (fs != c->scopes.end()) {
            for (const auto &pat : fs->second.deny)
              if (match(pat) || possible_descendant(pat)) {
                d.capability = c->id;
                d.rule = pat;
                return deny(reason::kScopeDenied,
                            "deny rule \"" + pat + "\" of capability \"" + c->id + "\" matches");
              }
          }
        }
      }
      bool any_allow = false;
      auto literal = [&](const std::string &lit, bool tree) {
        std::string l = lit, v = value;
        if (kind == "path") {
          auto n = normalize_scope_path(lit);
          if (!n) return false;
          l = *n;
        }
        if (ci) {
          for (char &ch : l) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
          for (char &ch : v) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        if (v == l) return true;
        if (!tree) return false;
        if (l == "/") return true;
        return v.size() > l.size() && v.compare(0, l.size(), l) == 0 && v[l.size()] == '/';
      };
      std::vector<const Capability *> allowing = granting;
      for (const Capability *c : applicable)
        if (c->session && grants(*c, r.permission)) allowing.push_back(c);
      bool accepted_grant_available = false;
      if (accept_fs_read || accept_fs_write) {
        for (const Capability *c : applicable) {
          if (!c->session) continue;
          bool accepted = (accept_fs_read && grants(*c, "fs:read")) ||
                          (accept_fs_write && grants(*c, "fs:write"));
          if (!accepted) continue;
          bool permission_granted = false;
          for (const Capability *g : granting)
            if ((accept_fs_read && grants(*g, "fs:read")) ||
                (accept_fs_write && grants(*g, "fs:write")))
              permission_granted = true;
          if (permission_granted) {
            accepted_grant_available = true;
            allowing.push_back(c);
          }
        }
      }
      for (const Capability *c : allowing) {
        auto it = c->scopes.find(s->name);
        if (it == c->scopes.end() && c->session && accepted_grant_available) {
          // A session/persisted fs grant accepted by a plugin path scope.
          if ((accept_fs_read && grants(*c, "fs:read")) || (accept_fs_write && grants(*c, "fs:write")))
            it = c->scopes.find("fs");
        }
        if (it == c->scopes.end()) continue;
        for (const auto &lit : it->second.exact) {
          any_allow = true;
          if (!r.subtree && literal(lit, false)) {
            d.capability = c->id;
            d.rule = lit;
            d.allowed = true;
            d.reason = reason::kAllowed;
            d.trace.push_back("session grant \"" + lit + "\" of \"" + c->id + "\" matches");
            d.trace.push_back("allowed");
            return d;
          }
        }
        for (const auto &lit : it->second.trees) {
          any_allow = true;
          if (literal(lit, true)) {
            d.capability = c->id;
            d.rule = lit + "/**";
            d.allowed = true;
            d.reason = reason::kAllowed;
            d.trace.push_back("session grant \"" + lit + "\" (and below) of \"" + c->id + "\" matches");
            d.trace.push_back("allowed");
            return d;
          }
        }
        for (const auto &pat : it->second.allow) {
          any_allow = true;
          bool allowed = r.subtree ? (pat == "**" ||
              (pat.size() >= 3 && pat.compare(pat.size() - 3, 3, "/**") == 0 &&
               scope_pattern_match(p, pat, value.back() == '/' ? value : value + "/", '/', ci))) : match(pat);
          if (allowed) {
            d.capability = c->id;
            d.rule = pat;
            d.trace.push_back("allow rule \"" + pat + "\" of capability \"" + c->id + "\" matches");
            d.allowed = true;
            d.reason = reason::kAllowed;
            d.trace.push_back("allowed");
            return d;
          }
        }
      }
      if (any_allow || s->required)
        return deny(reason::kScopeNotAllowed, any_allow ? "no allow rule matches \"" + value + "\""
                                                        : std::string("scope \"") + s->name +
                                                              "\" requires an allow rule and none is granted");
      d.trace.push_back(std::string("scope \"") + s->name + "\": no rules, not required");
    }
  }
  d.allowed = true;
  d.reason = reason::kAllowed;
  d.trace.push_back("allowed by capability \"" + d.capability + "\"");
  return d;
}

json::Value Decision::to_json(bool detailed) const {
  json::Value o = json::Value::object();
  o.set("allowed", json::Value::boolean(allowed));
  o.set("reason", json::Value::string(reason));
  o.set("permission", json::Value::string(permission));
  if (!detailed) return o;
  if (!capability.empty()) o.set("capability", json::Value::string(capability));
  if (!rule.empty()) o.set("rule", json::Value::string(rule));
  if (!value.empty()) o.set("value", json::Value::string(value));
  json::Value t = json::Value::array();
  for (const auto &line : trace) t.push(json::Value::string(line));
  o.set("trace", std::move(t));
  return o;
}

// ---- parsing --------------------------------------------------------------------------

namespace {

bool string_list(const json::Value *v, std::vector<std::string> &out, const std::string &where, std::string &error) {
  if (!v) return true;
  if (!v->is_array()) {
    error = where + ": expected an array of strings";
    return false;
  }
  for (const auto &item : v->items()) {
    if (!item.is_string() || item.text().empty() || item.text().size() > 1024) {
      error = where + ": expected non-empty strings";
      return false;
    }
    out.push_back(item.text());
  }
  return true;
}

}  // namespace

std::optional<std::vector<Capability>> parse_capabilities(const json::Value &v, std::string &error,
                                                          const std::vector<std::string> *plugin_names) {
  if (!v.is_array()) {
    error = "capabilities: expected an array";
    return std::nullopt;
  }
  std::vector<Capability> caps;
  for (size_t i = 0; i < v.items().size(); i++) {
    const json::Value &c = v.items()[i];
    std::string where = "capabilities[" + std::to_string(i) + "]";
    if (!c.is_object()) {
      error = where + ": expected an object";
      return std::nullopt;
    }
    Capability cap;
    for (const auto &kv : c.fields()) {
      const std::string &k = kv.first;
      const json::Value &x = kv.second;
      std::string w = where + "." + k;
      if (k == "id") {
        if (!x.is_string() || !ops::check_format("window-label", x.text())) {
          error = w + ": expected 1-64 characters of [A-Za-z0-9_-]";
          return std::nullopt;
        }
        cap.id = x.text();
      } else if (k == "description") {
        if (!x.is_string()) {
          error = w + ": expected a string";
          return std::nullopt;
        }
        cap.description = x.text();
      } else if (k == "windows") {
        if (!string_list(&x, cap.windows, w, error)) return std::nullopt;
      } else if (k == "origins") {
        if (!string_list(&x, cap.origins, w, error)) return std::nullopt;
      } else if (k == "platforms") {
        if (!string_list(&x, cap.platforms, w, error)) return std::nullopt;
        for (const auto &pl : cap.platforms)
          if (pl != "linux" && pl != "windows" && pl != "macos" && pl != "android" && pl != "ios") {
            error = w + ": unknown platform \"" + pl + "\"";
            return std::nullopt;
          }
      } else if (k == "permissions" || k == "deny") {
        auto &list = k == "deny" ? cap.deny : cap.permissions;
        if (!string_list(&x, list, w, error)) return std::nullopt;
        for (const auto &perm : list)
          if (!ops::known_permission(perm, plugin_names)) {
            error = w + ": unknown permission \"" + perm + "\"";
            return std::nullopt;
          }
      } else if (k == "scopes") {
        if (!x.is_object()) {
          error = w + ": expected an object";
          return std::nullopt;
        }
        for (const auto &sc : x.fields()) {
          std::string ws = w + "." + sc.first;
          if (!sc.second.is_object()) {
            error = ws + ": expected an object with allow and deny";
            return std::nullopt;
          }
          ScopeRules rules;
          for (const auto &rk : sc.second.fields()) {
            if (rk.first == "allow") {
              if (!string_list(&rk.second, rules.allow, ws + ".allow", error)) return std::nullopt;
            } else if (rk.first == "deny") {
              if (!string_list(&rk.second, rules.deny, ws + ".deny", error)) return std::nullopt;
            } else {
              error = ws + "." + rk.first + ": unknown key";
              return std::nullopt;
            }
          }
          cap.scopes[sc.first] = std::move(rules);
        }
      } else {
        error = w + ": unknown key";
        return std::nullopt;
      }
    }
    if (cap.id.empty()) {
      error = where + ".id: required";
      return std::nullopt;
    }
    if (cap.windows.empty()) {
      error = where + ".windows: required (use [\"*\"] for every window)";
      return std::nullopt;
    }
    for (const auto &other : caps)
      if (other.id == cap.id) {
        error = where + ".id: duplicate \"" + cap.id + "\"";
        return std::nullopt;
      }
    caps.push_back(std::move(cap));
  }
  return caps;
}

}  // namespace tureen::policy
