// The test runner owns its CLI contract, sessions and evidence internals.
// Only fixed commands and named switches cross the MCP adapter boundary.
#pragma once
#include "common.h"

namespace tureen::cli {
inline std::vector<std::string> test_command(const std::string &op, const json::Value &args) {
  std::vector<std::string> argv;
  if (op == "evidence.get") {
    argv = {"evidence", "get", args.get("id")->text()};
  } else if (op == "evidence.collect") {
    argv = {"evidence","collect"};
    if (auto id = args.get("session")) { argv.push_back("--session"); argv.push_back(id->text()); }
  } else {
    argv = {"test"};
    if (op == "test.list") argv.push_back("--list");
    for (const char *key : {"name", "file"})
      if (auto v = args.get(key)) { argv.push_back("--" + std::string(key)); argv.push_back(v->text()); }
  }
  return argv;
}
}  // namespace tureen::cli
