// Policy engine: example cases and property tests
// (specs/security/SECURITY_MODEL.md#capabilities-permissions-and-scopes).
#include <random>

#include "check.h"
#include "json.h"
#include "manifest.h"
#include "policy.h"

using namespace tureen;
using namespace tureen::policy;

namespace {

Policy load(const char *caps) {
  std::string error;
  auto pr = json::parse(caps);
  if (!pr.ok()) std::fprintf(stderr, "bad test JSON: %s\n", caps);
  auto c = parse_capabilities(pr.value, error);
  if (!c) std::fprintf(stderr, "parse_capabilities: %s\n", error.c_str());
  Policy p;
  if (c) p.capabilities = *c;
  p.variables["$APPDATA"] = "/data/share/com.example.app";
  return p;
}

const ops::ScopeSpec kWindowScope{"window", "value", "label", false};
const ops::ScopeSpec kPathScope{"fs", "path", "path", true};

Decision ask(const Policy &p, const char *window, const char *perm, const ops::ScopeSpec *scope = nullptr,
             const char *args = nullptr, const char *origin = "tureen://app", const char *platform = "linux") {
  static json::Value a;
  a = args ? json::parse(args).value : json::Value::object();
  Request r;
  r.window = window;
  r.origin = origin;
  r.platform = platform;
  r.permission = perm;
  r.scope = scope;
  r.args = &a;
  return decide(p, r);
}

// Reference glob matcher: plain recursion, exponential but obviously right.
bool ref_glob(const std::string &p, size_t i, const std::string &t, size_t j, char sep) {
  if (i == p.size()) return j == t.size();
  if (p[i] == '*') {
    bool dbl = i + 1 < p.size() && p[i + 1] == '*';
    if (dbl && sep && i + 2 < p.size() && p[i + 2] == sep) {
      // "**/": zero directories, or text up to and including a separator.
      if (ref_glob(p, i + 3, t, j, sep)) return true;
      for (size_t k = j; k < t.size(); k++)
        if (t[k] == sep && ref_glob(p, i + 3, t, k + 1, sep)) return true;
      return false;
    }
    size_t next = dbl ? i + 2 : i + 1;
    bool cross = dbl || !sep;
    for (size_t k = j;; k++) {
      if (ref_glob(p, next, t, k, sep)) return true;
      if (k == t.size() || (!cross && t[k] == sep)) return false;
    }
  }
  if (j == t.size()) return false;
  if (p[i] == '?') return (!sep || t[j] != sep) && ref_glob(p, i + 1, t, j + 1, sep);
  return p[i] == t[j] && ref_glob(p, i + 1, t, j + 1, sep);
}

}  // namespace

TEST(glob_examples) {
  CHECK(glob_match("/a/*.txt", "/a/b.txt", '/'));
  CHECK(!glob_match("/a/*.txt", "/a/b/c.txt", '/'));
  CHECK(glob_match("/a/**", "/a/b/c.txt", '/'));
  CHECK(glob_match("/a/**/c.txt", "/a/c.txt", '/'));
  CHECK(glob_match("/a/**/c.txt", "/a/x/y/c.txt", '/'));
  CHECK(!glob_match("/a/**/c.txt", "/a/xc.txt", '/'));
  CHECK(glob_match("main-?", "main-1", 0));
  CHECK(glob_match("editor-*", "editor-a/b", 0));
  CHECK(glob_match("/A/b", "/a/B", '/', true));
  CHECK(!glob_match("/A/b", "/a/B", '/', false));
}

TEST(glob_matches_reference) {
  std::mt19937 rng(12345);
  const char alpha[] = {'a', 'b', '/', '*', '?'};
  const char text_alpha[] = {'a', 'b', '/'};
  for (int iter = 0; iter < 20000; iter++) {
    std::string p, t;
    int pl = static_cast<int>(rng() % 8), tl = static_cast<int>(rng() % 9);
    for (int i = 0; i < pl; i++) p.push_back(alpha[rng() % 5]);
    for (int i = 0; i < tl; i++) t.push_back(text_alpha[rng() % 3]);
    for (char sep : {'/', '\0'}) {
      bool want = ref_glob(p, 0, t, 0, sep), got = glob_match(p, t, sep);
      if (want != got) std::fprintf(stderr, "glob \"%s\" vs \"%s\" sep=%d: want %d\n", p.c_str(), t.c_str(), sep, want);
      CHECK_EQ(want, got);
    }
  }
}

TEST(normalize_paths) {
  CHECK(normalize_scope_path("/a//b/./c/") == std::optional<std::string>("/a/b/c"));
  CHECK(normalize_scope_path("D:\\Data\\x\\.\\f") == std::optional<std::string>("D:/Data/x/f"));
  CHECK(normalize_scope_path("\\\\server\\share\\f") == std::optional<std::string>("//server/share/f"));
  CHECK(normalize_scope_path("/") == std::optional<std::string>("/"));
  CHECK(!normalize_scope_path("relative/f"));
  CHECK(!normalize_scope_path("/a/../etc/passwd"));
  CHECK(!normalize_scope_path("\\\\?\\C:\\x"));
  CHECK(!normalize_scope_path("\\\\.\\pipe\\x"));
  CHECK(!normalize_scope_path("///?/x"));  // found by fuzz_policy
  CHECK(!normalize_scope_path("//"));
  CHECK(!normalize_scope_path("//./x"));
  CHECK(!normalize_scope_path(std::string("/a\0b", 4)));
}

TEST(no_policy_denies_everything) {
  Policy p;
  CHECK_EQ(ask(p, "main", "window:read").reason, std::string(reason::kNoCapability));
  CHECK(ask(p, "main", "").allowed);  // operations without a permission
}

TEST(windows_origins_and_platforms) {
  Policy p = load(R"([{"id":"main","windows":["main"],"permissions":["window:read"]},
                      {"id":"win-only","windows":["*"],"platforms":["windows"],"permissions":["app:exit"]}])");
  CHECK(ask(p, "main", "window:read").allowed);
  CHECK(!ask(p, "other", "window:read").allowed);
  CHECK(!ask(p, "main", "window:read", nullptr, nullptr, "https://evil.example").allowed);
  CHECK(!ask(p, "main", "app:exit").allowed);
  CHECK(ask(p, "main", "app:exit", nullptr, nullptr, "tureen://app", "windows").allowed);
}

TEST(module_wildcard_and_deny_wins) {
  Policy p = load(R"([{"id":"all","windows":["*"],"permissions":["window:*"]},
                      {"id":"no-close","windows":["main"],"deny":["window:close"]}])");
  CHECK(ask(p, "main", "window:modify").allowed);
  CHECK(ask(p, "other", "window:close").allowed);
  Decision d = ask(p, "main", "window:close");
  CHECK(!d.allowed);
  CHECK_EQ(d.reason, std::string(reason::kDenied));
  CHECK_EQ(d.capability, std::string("no-close"));
}

TEST(value_scopes) {
  Policy p = load(R"([{"id":"c","windows":["*"],"permissions":["window:modify"],
                       "scopes":{"window":{"allow":["editor-*"],"deny":["editor-secret"]}}}])");
  CHECK(ask(p, "main", "window:modify", &kWindowScope, R"({"label":"editor-1"})").allowed);
  CHECK_EQ(ask(p, "main", "window:modify", &kWindowScope, R"({"label":"editor-secret"})").reason,
           std::string(reason::kScopeDenied));
  CHECK_EQ(ask(p, "main", "window:modify", &kWindowScope, R"({"label":"main"})").reason,
           std::string(reason::kScopeNotAllowed));
  CHECK(ask(p, "main", "window:modify", &kWindowScope).allowed);  // optional scope, parameter absent
}

TEST(path_scopes) {
  Policy p = load(R"([{"id":"fs","windows":["*"],"permissions":["window:read"],
                       "scopes":{"fs":{"allow":["$APPDATA/**"],"deny":["$APPDATA/secrets/**"]}}}])");
  auto q = [&](const char *path) {
    std::string args = std::string("{\"path\":\"") + path + "\"}";
    return ask(p, "main", "window:read", &kPathScope, args.c_str());
  };
  CHECK(q("/data/share/com.example.app/notes/a.md").allowed);
  CHECK(q("/data/share/com.example.app//notes/./a.md").allowed);
  CHECK_EQ(q("/data/share/com.example.app/secrets/k").reason, std::string(reason::kScopeDenied));
  CHECK_EQ(q("/data/share/com.example.app/../x").reason, std::string(reason::kBadScopeValue));
  CHECK_EQ(q("/data/share/com.example.application/x").reason, std::string(reason::kScopeNotAllowed));
  CHECK_EQ(q("notes/a.md").reason, std::string(reason::kBadScopeValue));
  CHECK_EQ(ask(p, "main", "window:read", &kPathScope).reason, std::string(reason::kBadScopeValue));
}

TEST(variable_values_are_literal) {
  Policy p = load(R"([{"id":"fs","windows":["*"],"permissions":["window:read"],
                       "scopes":{"fs":{"allow":["$APPDATA/**"]}}}])");
  p.variables["$APPDATA"] = "/data/a*";
  json::Value args = json::parse(R"({"path":"/data/abc/f"})").value;
  Request r;
  r.window = "main";
  r.origin = "tureen://app";
  r.platform = "linux";
  r.permission = "window:read";
  r.scope = &kPathScope;
  r.args = &args;
  CHECK(!decide(p, r).allowed);
  args = json::parse(R"({"path":"/data/a*/f"})").value;
  CHECK(decide(p, r).allowed);
}

TEST(unknown_variable_matches_nothing) {
  Policy p = load(R"([{"id":"fs","windows":["*"],"permissions":["window:read"],
                       "scopes":{"fs":{"allow":["$NOPE/**"]}}}])");
  CHECK(!ask(p, "main", "window:read", &kPathScope, R"({"path":"/x"})").allowed);
}

TEST(required_scope_without_rules) {
  Policy p = load(R"([{"id":"c","windows":["*"],"permissions":["window:read"]}])");
  CHECK_EQ(ask(p, "main", "window:read", &kPathScope, R"({"path":"/x"})").reason,
           std::string(reason::kScopeNotAllowed));
}

// Property: adding a capability never turns an allowed decision whose
// reason is "deny" into allow, and adding a deny never allows anything.
TEST(property_deny_is_monotonic) {
  std::mt19937 rng(7);
  const char *perms[] = {"window:read", "window:modify", "window:close", "app:exit"};
  const char *wins[] = {"main", "editor-1", "other"};
  const char *pats[] = {"*", "main", "editor-*", "x"};
  for (int iter = 0; iter < 2000; iter++) {
    Policy p;
    int n = 1 + static_cast<int>(rng() % 3);
    for (int i = 0; i < n; i++) {
      Capability c;
      c.id = "c" + std::to_string(i);
      c.windows = {pats[rng() % 4]};
      c.permissions = {perms[rng() % 4], perms[rng() % 4]};
      if (rng() % 2) c.scopes["window"].allow = {pats[rng() % 4]};
      p.capabilities.push_back(c);
    }
    const char *perm = perms[rng() % 4];
    const char *win = wins[rng() % 3];
    std::string args = std::string("{\"label\":\"") + wins[rng() % 3] + "\"}";
    bool before = ask(p, win, perm, &kWindowScope, args.c_str()).allowed;
    // More grants never deny what was allowed.
    Policy more = p;
    Capability g;
    g.id = "extra";
    g.windows = {"*"};
    g.permissions = {perms[rng() % 4]};
    more.capabilities.push_back(g);
    if (before) CHECK(ask(more, win, perm, &kWindowScope, args.c_str()).allowed);
    // A deny of the permission for every window always denies.
    Policy denied = p;
    Capability d;
    d.id = "deny";
    d.windows = {"*"};
    d.deny = {perm};
    denied.capabilities.push_back(d);
    CHECK_EQ(ask(denied, win, perm, &kWindowScope, args.c_str()).reason, std::string(reason::kDenied));
    // A scope deny rule matching the value always denies.
    Policy sdeny = p;
    Capability s;
    s.id = "sdeny";
    s.windows = {"*"};
    s.scopes["window"].deny = {"*"};
    sdeny.capabilities.push_back(s);
    Decision ds = ask(sdeny, win, perm, &kWindowScope, args.c_str());
    CHECK(!ds.allowed);
  }
}

// Property: capabilities for one window never grant anything to another.
TEST(property_windows_are_isolated) {
  Policy p = load(R"([{"id":"editor","windows":["editor-*"],"permissions":["window:*","app:*"]}])");
  for (const char *perm : {"window:read", "window:create", "window:close", "window:modify", "app:read", "app:exit"}) {
    CHECK(ask(p, "editor-7", perm).allowed);
    CHECK_EQ(ask(p, "main", perm).reason, std::string(reason::kNoCapability));
  }
}

TEST(parse_errors_name_the_key) {
  std::string error;
  auto bad = [&](const char *caps, const char *want) {
    error.clear();
    auto r = parse_capabilities(json::parse(caps).value, error);
    CHECK(!r);
    if (error.find(want) == std::string::npos) std::fprintf(stderr, "error \"%s\" lacks \"%s\"\n", error.c_str(), want);
    CHECK(error.find(want) != std::string::npos);
  };
  bad(R"([{"windows":["*"]}])", "capabilities[0].id: required");
  bad(R"([{"id":"a"}])", "capabilities[0].windows: required");
  bad(R"([{"id":"a","windows":["*"],"permissions":["fs:everything"]}])", "unknown permission");
  bad(R"([{"id":"a","windows":["*"],"color":"red"}])", "capabilities[0].color: unknown key");
  bad(R"([{"id":"a","windows":["*"]},{"id":"a","windows":["*"]}])", "duplicate");
  bad(R"([{"id":"a","windows":["*"],"platforms":["beos"]}])", "unknown platform");
  bad(R"([{"id":"a","windows":["*"],"scopes":{"fs":{"allow":["/x"],"maybe":[]}}}])", "unknown key");
}

TEST(decision_json) {
  Policy p = load(R"([{"id":"c","windows":["main"],"permissions":["window:read"]}])");
  Decision d = ask(p, "main", "window:read");
  json::Value brief = d.to_json(false), full = d.to_json(true);
  CHECK(brief.get("trace") == nullptr);
  CHECK(full.get("trace") != nullptr && full.get("trace")->items().size() >= 2);
  CHECK_EQ(full.get("capability")->text(), std::string("c"));
}

TEST(manifest_parse) {
  std::string error;
  auto m = parse_manifest(R"({
    // comment
    "$schema": "https://example.invalid/schema.json",
    "app": { "id": "com.example.notes", "name": "Notes", "version": "1.2.0" },
    "windows": [ { "label": "main", "title": "Notes /* not a comment */", "width": 900,
                   "minWidth": 640, "minHeight": 480, "center": false,
                   "backgroundColor": "#1e1e1eff", "titleBarStyle": "overlay",
                   "hiddenTitle": true, "theme": "dark", "state": true,
                   "preventOverflow": false, "trafficLightPosition": { "x": 16, "y": 28 } } ],
    "capabilities": [ { "id": "main", "windows": ["main"], "permissions": ["window:read"] } ],
    "security": { "csp": "default-src 'self'" },
    "frontend": { "root": "web", "devServer": "none", "devUrl": "http://127.0.0.1:5173/", "dist": "web/out",
                  "buildCommand": "npm run build" },
    "bundle": {
      "externalBin": ["bin/ffmpeg", "bin/ffprobe"],
      "resources": ["assets", "licenses/third-party.txt"],
      "icon": "icons/icon.icns",
      "copyright": "Copyright 2026 Example",
      "macos": { "minimumSystemVersion": "13.0", "category": "public.app-category.video" }
    }
  })", error);
  if (!m) std::fprintf(stderr, "manifest: %s\n", error.c_str());
  CHECK(m.has_value());
  if (m) {
    CHECK(!m->has_plugins);
    CHECK_EQ(m->app.id, std::string("com.example.notes"));
    CHECK_EQ(m->windows.size(), size_t(1));
    CHECK_EQ(m->windows[0].title, std::string("Notes /* not a comment */"));
    CHECK_EQ(m->windows[0].width, 900);
    CHECK(m->windows[0].visible);
    CHECK_EQ(m->windows[0].min_width, 640);
    CHECK_EQ(m->windows[0].min_height, 480);
    CHECK(!m->windows[0].center);
    CHECK_EQ(m->windows[0].background_color, std::string("#1e1e1eff"));
    CHECK(m->windows[0].title_bar_style == TitleBarStyle::Overlay);
    CHECK(m->windows[0].hidden_title);
    CHECK(m->windows[0].theme == WindowTheme::Dark);
    CHECK(m->windows[0].state);
    CHECK(!m->windows[0].prevent_overflow);
    CHECK(m->windows[0].has_traffic_light_position);
    CHECK_EQ(m->windows[0].traffic_light_x, 16);
    CHECK_EQ(m->windows[0].traffic_light_y, 28);
    CHECK_EQ(m->capabilities.size(), size_t(1));
    CHECK(m->csp == std::optional<std::string>("default-src 'self'"));
    CHECK_EQ(m->frontend.root, std::string("web"));
    CHECK_EQ(m->frontend.dev_server, std::string("none"));
    CHECK_EQ(m->frontend.dev_url, std::string("http://127.0.0.1:5173/"));
    CHECK_EQ(m->frontend.dist, std::string("web/out"));
    CHECK_EQ(m->frontend.build_command, std::string("npm run build"));
    CHECK_EQ(m->bundle.external_bin.size(), size_t(2));
    CHECK_EQ(m->bundle.external_bin[0], std::string("bin/ffmpeg"));
    CHECK_EQ(m->bundle.resources.size(), size_t(2));
    CHECK_EQ(m->bundle.resources[1], std::string("licenses/third-party.txt"));
    CHECK_EQ(m->bundle.icon, std::string("icons/icon.icns"));
    CHECK_EQ(m->bundle.copyright, std::string("Copyright 2026 Example"));
    CHECK_EQ(m->bundle.macos.minimum_system_version, std::string("13.0"));
    CHECK_EQ(m->bundle.macos.category, std::string("public.app-category.video"));
  }
  // Bundle defaults: a bare object leaves the arrays empty and macOS at 11.0.
  if (auto d = parse_manifest(R"({"bundle":{}})", error)) {
    CHECK(d->bundle.external_bin.empty());
    CHECK(d->bundle.resources.empty());
    CHECK(d->bundle.icon.empty());
    CHECK_EQ(d->bundle.macos.minimum_system_version, std::string("11.0"));
  } else {
    CHECK(false);
  }
  {
    auto with_plugins = parse_manifest(R"({"plugins":{"echo":{"path":"plugins/echo"}}})", error);
    CHECK(with_plugins && with_plugins->has_plugins && with_plugins->plugins.size() == 1 &&
          with_plugins->plugins[0].start == "lazy");
    auto empty_plugins = parse_manifest(R"({"plugins":{}})", error);
    CHECK(empty_plugins && !empty_plugins->has_plugins);
  }
  auto bad = [&](const char *text, const char *want) {
    error.clear();
    CHECK(!parse_manifest(text, error));
    if (error.find(want) == std::string::npos) std::fprintf(stderr, "error \"%s\" lacks \"%s\"\n", error.c_str(), want);
    CHECK(error.find(want) != std::string::npos);
  };
  bad(R"({"apps":{}})", "apps: unknown key");
  bad(R"({"app":{"id":"notes"}})", "app.id");
  bad(R"({"windows":[{"label":"a b"}]})", "windows[0].label");
  bad(R"({"windows":[{"label":"a","url":"https://x.example/"}]})", "windows[0].url");
  bad(R"({"windows":[{"label":"a"},{"label":"a"}]})", "duplicate");
  bad(R"({"windows":[{"label":"a","visible":"no"}]})", "windows[0].visible: expected true or false");
  bad(R"({"windows":[{"label":"a","minWidth":-1}]})", "windows[0].minWidth");
  bad(R"({"windows":[{"label":"a","minHeight":20000}]})", "windows[0].minHeight");
  bad(R"({"windows":[{"label":"a","center":"yes"}]})", "windows[0].center");
  bad(R"({"windows":[{"label":"a","backgroundColor":"red"}]})", "backgroundColor");
  bad(R"({"windows":[{"label":"a","backgroundColor":"#12345"}]})", "backgroundColor");
  bad(R"({"windows":[{"label":"a","backgroundColor":"#gggggg"}]})", "backgroundColor");
  bad(R"({"windows":[{"label":"a","titleBarStyle":"transparent"}]})", "windows[0].titleBarStyle");
  bad(R"({"windows":[{"label":"a","hiddenTitle":1}]})", "windows[0].hiddenTitle");
  bad(R"({"windows":[{"label":"a","theme":"sepia"}]})", "windows[0].theme");
  bad(R"({"windows":[{"label":"a","state":"on"}]})", "windows[0].state");
  bad(R"({"windows":[{"label":"a","preventOverflow":0}]})", "windows[0].preventOverflow");
  bad(R"({"windows":[{"label":"a","shadow":true}]})", "windows[0].shadow: unknown key");
  bad(R"({"windows":[{"label":"a","trafficLightPosition":16}]})", "windows[0].trafficLightPosition");
  bad(R"({"windows":[{"label":"a","trafficLightPosition":{"x":1}}]})", "windows[0].trafficLightPosition.y");
  bad(R"({"windows":[{"label":"a","trafficLightPosition":{"x":1,"y":2,"z":3}}]})",
      "windows[0].trafficLightPosition.z: unknown key");
  bad(R"({"windows":[{"label":"a","trafficLightPosition":{"x":-1,"y":0}}]})", "windows[0].trafficLightPosition.x");
  bad(R"({"windows":[{"label":"a","trafficLightPosition":{"x":1.5,"y":0}}]})", "windows[0].trafficLightPosition.x");
  bad(R"({"windows":[{"label":"a","trafficLightPosition":{"x":0,"y":2000}}]})", "windows[0].trafficLightPosition.y");
  if (auto d = parse_manifest(R"({"windows":[{"label":"a"}]})", error)) {
    const WindowSpec &w = d->windows.at(0);
    CHECK_EQ(w.min_width, 0);
    CHECK_EQ(w.min_height, 0);
    CHECK(w.center);           // Tureen centers by default
    CHECK(w.background_color.empty());
    CHECK(w.title_bar_style == TitleBarStyle::Visible);
    CHECK(!w.hidden_title);
    CHECK(w.theme == WindowTheme::System);
    CHECK(!w.state);
    CHECK(w.prevent_overflow);
    CHECK(!w.has_traffic_light_position);
    CHECK_EQ(w.traffic_light_x, 0);
    CHECK_EQ(w.traffic_light_y, 0);
  } else {
    CHECK(false);
  }
  bad(R"({"security":{"csp":"a\nb"}})", "single line");
  bad(R"({ /* open )", "unterminated comment");
  bad(R"({"frontend":{"root":"../x"}})", "frontend.root");
  bad(R"({"frontend":{"root":"/etc"}})", "frontend.root");
  bad(R"({"frontend":{"devServer":"webpack"}})", "frontend.devServer");
  bad(R"({"frontend":{"devUrl":"http://example.com:80/"}})", "frontend.devUrl");
  bad(R"({"frontend":{"dist":"../x"}})", "frontend.dist");
  bad(R"({"frontend":{"buildCommand":"a\nb"}})", "frontend.buildCommand");
  bad(R"({"frontend":{"output":"x"}})", "frontend.output: unknown key");
  bad(R"({"bundle":[]})", "bundle: expected an object");
  bad(R"({"bundle":{"targets":["app"]}})", "bundle.targets: unknown key");
  bad(R"({"bundle":{"externalBin":"bin/ffmpeg"}})", "bundle.externalBin: expected an array");
  bad(R"({"bundle":{"externalBin":["/usr/bin/ffmpeg"]}})", "bundle.externalBin[0]");
  bad(R"({"bundle":{"externalBin":["../ffmpeg"]}})", "bundle.externalBin[0]");
  bad(R"({"bundle":{"externalBin":[1]}})", "bundle.externalBin[0]");
  bad(R"({"bundle":{"resources":["assets/../../x"]}})", "bundle.resources[0]");
  bad(R"({"bundle":{"resources":["."]}})", "bundle.resources[0]");
  bad(R"({"bundle":{"icon":"icons/icon.png"}})", "bundle.icon: expected a .icns file");
  bad(R"({"bundle":{"icon":"/icons/icon.icns"}})", "bundle.icon");
  bad(R"({"bundle":{"copyright":"a\nb"}})", "bundle.copyright: must be a single line");
  bad(R"({"bundle":{"macos":[]}})", "bundle.macos: expected an object");
  bad(R"({"bundle":{"macos":{"minimumSystemVersion":"13.x"}}})", "bundle.macos.minimumSystemVersion");
  bad(R"({"bundle":{"macos":{"minimumSystemVersion":"13."}}})", "bundle.macos.minimumSystemVersion");
  bad(R"({"bundle":{"macos":{"minimumSystemVersion":"13.0","deployment":"x"}}})", "bundle.macos.deployment: unknown key");
  bad(R"({"bundle":{"macos":{"category":""}}})", "bundle.macos.category");
  CHECK(valid_project_path("web"));
  CHECK(valid_project_path("a/b"));
  CHECK(valid_project_path("."));  CHECK(!valid_project_path("a/../b"));
  CHECK(!valid_project_path("C:x"));
  CHECK(!valid_project_path("a//b"));
  CHECK(valid_dev_url("http://localhost:3000"));
  CHECK(valid_dev_url("http://[::1]:3000/app/"));
  CHECK(!valid_dev_url("http://localhost:3000@example.com/"));
  CHECK(!valid_dev_url("http://localhost.evil:3000/"));
  CHECK(!valid_dev_url("https://localhost:3000/"));
  CHECK(valid_app_id("com.example.notes"));
  CHECK(!valid_app_id("com..x"));
  CHECK(!valid_app_id("1com.x"));
  CHECK(!valid_app_id("com"));
  CHECK(ops::check_format("color", "#1e1e1e"));
  CHECK(ops::check_format("color", "#1E1E1EFF"));
  CHECK(!ops::check_format("color", "#1e1e"));
  CHECK(!ops::check_format("color", "1e1e1e"));
  CHECK(!ops::check_format("color", "#1e1e1ex"));
}

TEST_MAIN
