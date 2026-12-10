// Phase 4 commands other than `dev`. See commands.cpp.
#pragma once

#include <optional>
#include <string>
#include <vector>

namespace tureen::cli {

int snapshot_main(const std::vector<std::string> &args);
int inspect_main(const std::vector<std::string> &args);
int act_main(const std::vector<std::string> &args);
int screenshot_main(const std::vector<std::string> &args);
int logs_main(const std::vector<std::string> &args);
int reload_main(const std::vector<std::string> &args);
int eval_main(const std::vector<std::string> &args);
int call_main(const std::vector<std::string> &args);
int updates_main(const std::vector<std::string> &args);
int session_main(const std::vector<std::string> &args);
int info_main(const std::vector<std::string> &args);
int doctor_main(const std::vector<std::string> &args);
int create_main(const std::vector<std::string> &args);
// TUREEN_DEV_RUNTIME, the directory of this executable, the store (Phase 5:
// run in place; with `project`, the project's locked version, and the project
// is locked and registered), or PATH.
std::optional<std::string> find_dev_runtime(const std::string *project = nullptr);
// `tureen mcp serve --stdio` (mcp.cpp).
int mcp_main(const std::vector<std::string> &args);
int agent_main(const std::vector<std::string> &args, bool catalog);

}  // namespace tureen::cli
