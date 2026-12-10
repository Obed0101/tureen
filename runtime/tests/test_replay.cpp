#include "check.h"
#include "../../cli/src/test_runner.h"

using tureen::cli::testing::export_test;
using tureen::cli::testing::valid_tape;
using tureen::json::parse;

namespace {
std::string tape(const std::string &action, const std::string &calls) {
  return "{\"version\":1,\"final\":[],\"inputs\":["+action+"],\"ipc\":["+calls+"]}";
}
const char *call = R"({"op":"store.get","args":{},"result":null,"completion":0})";
}  // namespace

TEST(no_actions_or_calls) {
  CHECK(valid_tape(parse(tape("","")).value));
  CHECK(!valid_tape(parse("{}").value));
}
TEST(calls_must_have_one_outcome_and_unique_completion_order) {
  CHECK(valid_tape(parse(tape("",call)).value));
  CHECK(!valid_tape(parse(tape("",std::string(call)+","+call)).value));
  CHECK(!valid_tape(parse(tape("",R"({"op":"test","args":{},"completion":0,"error":"E_FAIL","result":null})")).value));
}
TEST(reject_unrecognized_inputs_and_impossible_dependencies) {
  CHECK(!valid_tape(parse(tape(R"({"kind":"eval","locator":{"by":"css","value":"input"},"afterCalls":0})","")).value));
  CHECK(!valid_tape(parse(tape(R"({"kind":"fill","locator":{"by":"css","value":"input"},"afterCalls":0})","")).value));
  CHECK(!valid_tape(parse(tape(R"({"kind":"click","locator":{"by":"css","value":"input"},"afterCalls":2})",call)).value));
}
TEST(export_escapes_data_as_literals) {
  auto v=parse(tape(R"({"kind":"fill","value":"a\"b","locator":{"by":"label","value":"Item"},"afterCalls":0})",call));
  auto source=export_test(v.value);
  // MSVC cannot stringize a raw literal that holds \" inside CHECK.
  const std::string fill=R"xx(win.getByLabel("Item").fill("a\"b"))xx";
  CHECK(source.find(fill)!=std::string::npos);
  CHECK(source.find("toHaveCalled(\"store.get\")")!=std::string::npos);
}
TEST_MAIN
