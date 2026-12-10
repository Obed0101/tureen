#pragma once
#include <string>
#include <vector>
#include "json.h"

namespace tureen::cli {
int migrate_main(const std::vector<std::string> &args);

namespace migration {
using V = json::Value;
struct Plan {
  V windows = V::array(), caps = V::array(), findings = V::array();
  size_t finding_bytes = 0;
  void note(const std::string &file, size_t line, std::string item, std::string action, bool mapped = false);
};
std::string source(Plan &, const std::string &file, const std::string &input, bool tauri, bool main);
}  // namespace migration
}  // namespace tureen::cli
