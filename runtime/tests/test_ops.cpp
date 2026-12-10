// Generated operation tables and the data-driven validator (ADR 0008).
#include <cstring>
#include <set>
#include <string>

#include "check.h"
#include "json.h"
#include "ops.h"

using namespace tureen;
using namespace tureen::ops;

namespace {
std::optional<std::string> check_args(const char *op, const char *args) {
  const OpSpec *s = find(op);
  if (!s) return std::string("no spec");
  return validate(*s->params, json::parse(args).value);
}
}  // namespace

TEST(tables_are_consistent) {
  CHECK(kOpCount > 0);
  std::set<std::string> names;
  for (size_t i = 0; i < kOpCount; i++) {
    const OpSpec &s = kOps[i];
    CHECK(names.insert(s.op).second);
    CHECK(std::strncmp(s.op, s.module, std::strlen(s.module)) == 0);
    CHECK(s.params && s.params->type == Type::Object);
    CHECK(s.platforms != 0);
    if (s.permission && *s.permission) CHECK(find_permission(s.permission) != nullptr);
    if (s.scope.name) {
      bool found = false;
      for (size_t f = 0; f < s.params->field_count; f++) found |= std::strcmp(s.params->fields[f].name, s.scope.param) == 0;
      CHECK(found);
    }
  }
  CHECK(find("window.setTitle") != nullptr);
  CHECK(find("nope.op") == nullptr);
}

TEST(validator) {
  CHECK(!check_args("window.setTitle", R"({"title":"Hello"})"));
  CHECK(!check_args("window.setTitle", R"({"title":"Hello","label":"main"})"));
  CHECK(check_args("window.setTitle", R"({})").has_value());                 // required
  CHECK(check_args("window.setTitle", R"({"title":5})").has_value());        // type
  CHECK(check_args("window.setTitle", R"({"title":"x","x":1})").has_value()); // unknown key
  CHECK(check_args("window.setTitle", R"({"title":"x","label":"a b"})").has_value());  // format
  CHECK(check_args("window.setSize", R"({"width":10,"height":300})").has_value());     // minimum
  CHECK(check_args("window.setSize", R"({"width":1.5,"height":300})").has_value());    // integer
  CHECK(!check_args("window.setSize", R"({"width":400,"height":300})"));
  auto e = check_args("window.setSize", R"({"width":"wide","height":300})");
  CHECK(e && e->find("params.width") != std::string::npos);
}

TEST(formats) {
  CHECK(check_format("window-label", "main"));
  CHECK(check_format("window-label", "editor_2-x"));
  CHECK(!check_format("window-label", ""));
  CHECK(!check_format("window-label", std::string(65, 'a')));
  CHECK(!check_format("window-label", "a/b"));
  CHECK(check_format("app-url", "/index.html"));
  CHECK(check_format("app-url", "/a/b.html?x=1#y"));
  CHECK(!check_format("app-url", "https://example.com/"));
  CHECK(!check_format("app-url", "//example.com/"));
  CHECK(!check_format("app-url", "/a/../b"));
  CHECK(!check_format("app-url", "index.html"));
  CHECK(check_format("event-name", "app:ready"));
  CHECK(!check_format("event-name", ""));
}

TEST(platforms) {
  CHECK(current_platform() != 0);
  CHECK(std::strlen(platform_name(current_platform())) > 0);
}

TEST_MAIN
