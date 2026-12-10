// `tureen permissions list|explain`: the Phase 3 slice of the CLI
// (specs/security/SECURITY_MODEL.md#explainable-denials).
#pragma once

#include <string>
#include <vector>

namespace tureen::cli {

// Exit codes: 0 allowed or listed, 1 denied, 2 usage or configuration error.
int permissions_main(const std::vector<std::string> &args);

}  // namespace tureen::cli
