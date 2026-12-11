// `tureen publish`: a signed update for modules.updater from a build artifact.
#pragma once

#include <string>
#include <vector>

#include "common.h"

namespace tureen::cli {

int publish_main(const std::vector<std::string> &args);

}  // namespace tureen::cli
