// Validate recorded data before passing it to a fresh WebView. Recordings
// contain data, never executable tests. Unknown actions fail closed.
#include "test_runner.h"

namespace tureen::cli::testing {
namespace {

bool string_field(const Value &object, const char *key, size_t max) {
  const auto *field = object.get(key);
  return field && field->is_string() && field->text().size() <= max;
}

const char *locator_method(const std::string &by) {
  if (by == "role") return "getByRole";
  if (by == "text") return "getByText";
  if (by == "label") return "getByLabel";
  if (by == "testId") return "getByTestId";
  if (by == "css") return "locator";
  return nullptr;
}

}  // namespace

bool valid_tape(const Value &v) {
  const auto *version = v.get("version"), *inputs = v.get("inputs"), *ipc = v.get("ipc"), *end = v.get("final");
  if (!version || version->as_int() != 1 || !inputs || !inputs->is_array() || inputs->items().size() > 512 ||
      !ipc || !ipc->is_array() || ipc->items().size() > 512 || !end || !end->is_array() || end->items().size() > 400)
    return false;

  int64_t prior = 0;
  for (const auto &input : inputs->items()) {
    const auto *kind = input.get("kind"), *locator = input.get("locator");
    if (!kind || !kind->is_string() || !locator || !string_field(*locator, "by", 16) ||
        !string_field(*locator, "value", 4096) || !locator_method(locator->get("by")->text()))
      return false;
    if (locator->get("name") && !string_field(*locator, "name", 4096)) return false;
    if (kind->text() != "click" && !(kind->text() == "fill" && string_field(input, "value", 65536))) return false;
    const auto *calls = input.get("afterCalls");
    auto n = calls ? calls->as_int() : std::nullopt;
    if (!n || *n < prior || static_cast<uint64_t>(*n) > ipc->items().size()) return false;
    prior = *n;
  }

  // Every call must settle once. A duplicated/missing ordinal could leave
  // a replay promise waiting forever for a predecessor that cannot exist.
  std::vector<bool> seen(ipc->items().size());
  for (const auto &call : ipc->items()) {
    const auto *args = call.get("args"), *result = call.get("result"), *error = call.get("error");
    if (!string_field(call, "op", 128) || !args || !args->is_object() || (result == nullptr) == (error == nullptr) ||
        (error && !string_field(call, "error", 128)))
      return false;
    const auto *order = call.get("completion");
    auto n = order ? order->as_int() : std::nullopt;
    if (!n || *n < 0 || static_cast<uint64_t>(*n) >= seen.size() || seen[*n]) return false;
    seen[*n] = true;
  }
  for (const auto &node : end->items())
    if (!string_field(node, "tag", 128)) return false;
  return true;
}

std::string export_test(const Value &v) {
  if (!valid_tape(v)) return {};
  std::string js = "import { test, expect } from \"@tureen/test\";\n\n"
                   "test(\"recorded session\", async ({ app }) => {\n  const win = await app.window(\"main\");\n";
  const auto &calls = v.get("ipc")->items();
  size_t next = 0;
  auto observed = [&](size_t limit) {
    while (next < limit) js += "  await expect(app.ipc).toHaveCalled(" + json::write(*calls[next++].get("op")) + ");\n";
  };
  for (const auto &input : v.get("inputs")->items()) {
    const auto after = input.get("afterCalls")->as_int();
    if (!after) return {};
    observed(static_cast<size_t>(*after));
    const auto &loc = *input.get("locator");
    const auto &by = loc.get("by")->text();
    js += "  await win." + std::string(locator_method(by)) + "(" + json::write(*loc.get("value"));
    if (by == "role" && loc.get("name")) js += ", {name: " + json::write(*loc.get("name")) + "}";
    js += ")." + input.get("kind")->text() + "(";
    if (input.get("kind")->text() == "fill") js += json::write(*input.get("value"));
    js += ");\n";
  }
  observed(calls.size());
  for (const auto &node : v.get("final")->items()) {
    auto role = node.get("role"), text = node.get("text");
    if (role && role->text() == "status" && text && text->is_string() && text->text() != "[redacted]") {
      auto literal = json::write(*text);
      js += "  await expect(win.getByRole(\"status\", {name: " + literal + "})).toHaveText(" + literal + ");\n";
    }
  }
  return js + "});\n";
}
}  // namespace tureen::cli::testing
