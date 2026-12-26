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
  CHECK(find("window.setTheme") != nullptr);
  CHECK(find("nope.op") == nullptr);
}

TEST(schema_table_boundaries) {
  Schema empty;
  empty.type = Type::Object;
  CHECK(!validate(empty, json::Value::object()));
  CHECK(validate(empty, json::parse(R"({"extra":true})").value));
  const char *const choices[] = {"first", "last"};
  Schema choice;
  choice.type = Type::String;
  choice.enum_values = choices;
  choice.enum_count = 2;
  CHECK(!validate(choice, json::Value::string("last")));
  CHECK(validate(choice, json::Value::string("other"), "item") == "item: must be one of first, last");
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
  // setTheme requires a valid appearance and takes an optional target label.
  CHECK(!check_args("window.setTheme", R"({"theme":"dark"})"));
  CHECK(!check_args("window.setTheme", R"({"theme":"light","label":"main"})"));
  CHECK(!check_args("window.setTheme", R"({"theme":"system"})"));
  CHECK(check_args("window.setTheme", R"({})").has_value());
  CHECK(check_args("window.setTheme", R"({"theme":"sepia"})").has_value());
  CHECK(check_args("window.setTheme", R"({"theme":"dark","label":"a b"})").has_value());
  auto e = check_args("window.setSize", R"({"width":"wide","height":300})");
  CHECK(e && e->find("params.width") != std::string::npos);
  // Close guard (P4b): force is a boolean, setCloseGuard needs enabled, and
  // cancelClose takes only an optional label.
  CHECK(!check_args("window.close", R"({"force":true})"));
  CHECK(!check_args("window.close", R"({"force":false})"));
  CHECK(check_args("window.close", R"({"force":"yes"})").has_value());
  CHECK(!check_args("window.setCloseGuard", R"({"enabled":true})"));
  CHECK(!check_args("window.setCloseGuard", R"({"enabled":false,"label":"main"})"));
  CHECK(check_args("window.setCloseGuard", R"({})").has_value());
  CHECK(check_args("window.setCloseGuard", R"({"enabled":1})").has_value());
  CHECK(!check_args("window.cancelClose", R"({})"));
  CHECK(!check_args("window.cancelClose", R"({"label":"main"})"));
  CHECK(check_args("window.cancelClose", R"({"label":"a b"})").has_value());
  // Window dragging (P5b): only an optional target label.
  CHECK(!check_args("window.startDragging", R"({})"));
  CHECK(!check_args("window.startDragging", R"({"label":"main"})"));
  CHECK(check_args("window.startDragging", R"({"label":"a b"})").has_value());
  CHECK(check_args("window.startDragging", R"({"x":1})").has_value());
  // Menu roles and mutation (P6a).
  CHECK(!check_args("menu.setWindowMenu",
                    R"({"items":[{"role":"app","label":"App","items":[{"id":"settings","label":"Settings"}]},{"label":"File","items":[{"id":"save","label":"Save"}]}]})"));
  CHECK(check_args("menu.setWindowMenu", R"({"items":[{"role":"nope","label":"X"}]})").has_value());
  CHECK(check_args("menu.setWindowMenu", R"({"items":[{"label":"X","role":5}]})").has_value());
  CHECK(!check_args("menu.setItem", R"({"id":"save"})"));
  CHECK(!check_args("menu.setItem", R"({"id":"save","label":"Save as","enabled":false,"accelerator":"Ctrl+S"})"));
  CHECK(check_args("menu.setItem", R"({"label":"x"})").has_value());
  CHECK(check_args("menu.setItem", R"({"id":"save","checked":"yes"})").has_value());
  CHECK(!check_args("menu.setSubmenuItems", R"({"id":"recent","items":[]})"));
  CHECK(!check_args("menu.setSubmenuItems", R"({"id":"recent","items":[{"role":"copy","label":"Copy"}]})"));
  CHECK(check_args("menu.setSubmenuItems", R"({"id":"recent","items":[{"role":"nope","label":"Nope"}]})").has_value());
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

TEST(nullable_results_and_p6b_params) {
  // os.accentColor: a #RRGGBB string or null.
  const OpSpec *accent = find("os.accentColor");
  CHECK(accent != nullptr && accent->result != nullptr);
  if (accent && accent->result) {
    CHECK(!validate(*accent->result, json::parse(R"({"accent":"#112233"})").value));
    CHECK(!validate(*accent->result, json::parse(R"({"accent":null})").value));
    CHECK(validate(*accent->result, json::parse(R"({"accent":5})").value).has_value());
  }
  // shell.open takes url or path; exactly one is enforced by the handler.
  CHECK(!check_args("shell.open", R"({"url":"https://example.org/"})"));
  CHECK(!check_args("shell.open", R"({"path":"/data/a.txt"})"));
  CHECK(!check_args("shell.open", R"({})"));
  CHECK(check_args("shell.open", R"({"url":"not a url x"})").has_value());
  CHECK(!check_args("shell.reveal", R"({"path":"/data/a.txt"})"));
  CHECK(check_args("shell.reveal", R"({})").has_value());
}

// process.run/spawn take maps keyed by manifest-declared group and block
// names: additionalProperties with a row schema, bounded by maxProperties.
TEST(process_template_maps) {
  CHECK(!check_args("process.run", R"({"command":"render","groups":{"video":[["0"]]}})"));
  CHECK(!check_args("process.run", R"({"command":"render","blocks":{"crf":["23"]}})"));
  CHECK(!check_args("process.run", R"({"command":"render","groups":{"video":[["0"]],"image":[["1"]]}})"));
  CHECK(!check_args("process.run", R"({"command":"render","groups":{"video":[["0"]]},"blocks":{"crf":["23"],"aac":[]}})"));
  CHECK(check_args("process.run", R"({"command":"render","groups":{"video":"not rows"}})").has_value());
  CHECK(check_args("process.run", R"({"command":"render","groups":{"video":[[1]]}})").has_value());
  CHECK(check_args("process.run", R"({"command":"render","groups":{"video":[["0",1]]}})").has_value());
  CHECK(check_args("process.run", R"({"command":"render","blocks":{"crf":"not a row"}})").has_value());
  CHECK(check_args("process.run", R"({"command":"render","nope":{}})").has_value());
  std::string rows = R"({"command":"render","groups":{"g":[)";
  for (int i = 0; i < 128; i++) rows += std::string(i ? "," : "") + "[]";
  rows += "]}}";
  CHECK(!check_args("process.run", rows.c_str()));
  rows.insert(rows.size() - 3, ",[]");  // 129 rows
  CHECK(check_args("process.run", rows.c_str()).has_value());
  std::string groups = R"({"command":"render","groups":{)";
  for (int i = 0; i < 32; i++) groups += std::string(i ? "," : "") + "\"g" + std::to_string(i) + "\":[[]]";
  groups += "}}";
  CHECK(!check_args("process.run", groups.c_str()));
  std::string too_many = groups;
  too_many.insert(too_many.size() - 2, ",\"g32\":[[]]");
  CHECK(check_args("process.run", too_many.c_str()).has_value());
}

TEST(platforms) {
  CHECK(current_platform() != 0);
  CHECK(std::strlen(platform_name(current_platform())) > 0);
}

TEST_MAIN
