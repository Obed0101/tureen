// Capability, permission and scope engine
// (specs/security/SECURITY_MODEL.md#capabilities-permissions-and-scopes).
//
// A capability grants permissions and scopes to windows (by label) and
// origins. Decisions follow three rules:
//   1. Only capabilities whose windows, origins and platforms match apply.
//   2. Deny wins: an explicit deny of the permission, or a scope deny rule
//      that matches, in any applicable capability denies the call.
//   3. Otherwise the call is allowed only if an applicable capability grants
//      the permission and, for operations with a required scope, one of the
//      granting capabilities has an allow rule that matches.
// Every decision carries a trace that explains it.
#pragma once

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "json.h"
#include "ops.h"

namespace tureen::policy {

struct ScopeRules {
  std::vector<std::string> allow, deny;
  // Literal values, not globs: session grants (Phase 6) add the paths a user
  // picked in a dialog here. `trees` also matches everything below a path.
  std::vector<std::string> exact, trees;
};

struct Capability {
  std::string id;
  std::string description;
  std::vector<std::string> windows;      // labels or glob patterns; "*" for all
  std::vector<std::string> origins;      // default {"tureen://app"}
  std::vector<std::string> platforms;    // empty: all
  std::vector<std::string> permissions;  // "fs:read" or "fs:*"
  std::vector<std::string> deny;         // permissions denied outright
  std::map<std::string, ScopeRules> scopes;
  // Session grant: never grants a permission by itself. Its allow rules
  // count only for permissions that another applicable capability grants,
  // and only for the permissions it lists.
  bool session = false;
};

struct Policy {
  std::vector<Capability> capabilities;
  // Variables expanded in path and url patterns, for example
  // {"$APPDATA", "/data/share/com.example"}.
  std::map<std::string, std::string> variables;
  bool case_insensitive_paths = false;  // Windows and macOS defaults
};

// Reasons are stable identifiers; tools and tests depend on them.
namespace reason {
inline constexpr const char *kAllowed = "allowed";
inline constexpr const char *kNoPermission = "no-op-permission";      // op needs none
inline constexpr const char *kNoCapability = "no-capability";         // nothing grants it
inline constexpr const char *kDenied = "permission-denied";           // explicit deny
inline constexpr const char *kScopeDenied = "scope-denied";           // a deny rule matched
inline constexpr const char *kScopeNotAllowed = "scope-not-allowed";  // no allow rule matched
inline constexpr const char *kBadScopeValue = "scope-value-invalid";  // e.g. relative path
inline constexpr const char *kReservedPath = "reserved-path";         // runtime-private path
inline constexpr const char *kUnsupportedPlatform = "unsupported-platform";
}  // namespace reason

struct Request {
  std::string_view window;  // window label
  std::string_view origin;  // from the engine, never from the message
  std::string_view platform;  // "linux", "windows", ...
  std::string_view permission;  // empty: the operation needs none
  const ops::ScopeSpec *scope = nullptr;
  const json::Value *args = nullptr;  // validated arguments
  // Value checked when the scope parameter is absent, for example the
  // caller's label for window operations that default to the calling window.
  std::string_view scope_default;
  bool subtree = false;  // require permission for every descendant, not just the named path
};

struct Decision {
  bool allowed = false;
  std::string reason;
  std::string permission;
  std::string capability;  // the capability that granted or denied
  std::string rule;        // the scope rule that matched, if any
  std::string value;       // the scope value checked, if any
  std::vector<std::string> trace;
  json::Value to_json(bool detailed) const;
};

Decision decide(const Policy &p, const Request &r);

// Parses the "capabilities" array of tureen.json. On error returns nullopt
// and sets `error` to a message that names the offending key. `plugin_names`
// lists declared plugins whose <name>:* permissions are provisionally known
// before the plugin ops files are loaded; tools validate the exact set later.
std::optional<std::vector<Capability>> parse_capabilities(const json::Value &v, std::string &error,
                                                          const std::vector<std::string> *plugin_names = nullptr);

// Glob match. With `sep` set, "*" and "?" stop at `sep` and "**" crosses it;
// without, "*" and "**" match anything.
bool glob_match(std::string_view pattern, std::string_view text, char sep, bool case_insensitive = false);

// Lexical normalization of an absolute path for scope checks: separators
// become "/", "." segments and repeated separators disappear. Returns
// nullopt for relative paths and paths with ".." segments. Symlinks are
// resolved by the module that touches the file system, not here.
std::optional<std::string> normalize_scope_path(std::string_view path);

// Matches a path or url scope pattern. A leading $VARIABLE is expanded and
// compared as literal text, so glob characters in its value do not widen the
// pattern; the rest of the pattern is a glob with `sep` as separator.
bool scope_pattern_match(const Policy &p, std::string_view pattern, std::string_view text, char sep, bool ci);

// Replaces a leading $VARIABLE in a pattern. Unknown variables leave the
// pattern unmatched (returns nullopt).
std::optional<std::string> expand(const Policy &p, std::string_view pattern);

}  // namespace tureen::policy
