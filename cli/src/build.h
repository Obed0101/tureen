// `tureen build` (Phase 5). POSIX only for now: on Windows the CLI reports
// E_UNSUPPORTED.
#pragma once

#include <string>
#include <vector>

#include "common.h"

namespace tureen::cli {

int build_main(const std::vector<std::string> &args);

}  // namespace tureen::cli
