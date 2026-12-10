// Policy inputs: tureen.json manifests, glob patterns and scope paths.
// Invariants: no crash; normalized paths are absolute, free of "." and ".."
// segments and stable under a second normalization; a pattern without glob
// characters matches exactly itself.
#include <cstdlib>

#include "manifest.h"
#include "policy.h"

using namespace tureen;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  std::string_view in(reinterpret_cast<const char *>(data), size);
  std::string error;
  (void)parse_manifest(in, error);

  size_t nl = in.find('\n');
  std::string_view pat = in.substr(0, nl), text = nl == std::string_view::npos ? std::string_view() : in.substr(nl + 1);
  if (pat.size() <= 256 && text.size() <= 1024) {
    for (char sep : {'/', '\0'}) {
      bool m = policy::glob_match(pat, text, sep);
      if (pat.find_first_of("*?") == std::string_view::npos && m != (pat == text)) std::abort();
    }
    policy::Policy p;
    p.variables["$APPDATA"] = "/data/app*";
    (void)policy::scope_pattern_match(p, pat, text, '/', true);
    policy::Capability c;
    c.windows = {"main"};
    c.permissions = {"http:fetch"};
    c.scopes["http"].allow.emplace_back(pat);
    p.capabilities.push_back(std::move(c));
    ops::ScopeSpec scope{"http", "url", "url", true};
    json::Value args = json::Value::object();
    args.set("url", json::Value::string(std::string(text)));
    (void)policy::decide(p, {"main", "tureen://app", "linux", "http:fetch", &scope, &args, {}});
  }

  if (auto n = policy::normalize_scope_path(in)) {
    if (n->find("/./") != std::string::npos || n->find("/../") != std::string::npos) std::abort();
    if (n->size() >= 3 && n->compare(n->size() - 3, 3, "/..") == 0) std::abort();
    if (n->find('\\') != std::string::npos) std::abort();
    if (policy::normalize_scope_path(*n) != n) std::abort();
  }
  return 0;
}
