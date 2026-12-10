#pragma once
#include "common.h"

namespace tureen::cli {
using WorkerFiles = std::vector<std::pair<std::string, std::string>>;
// The file names are logical pack entries, never paths for extraction.
int worker_build(const Args &args, const std::string &project, const std::string &manifest,
                 const WorkerFiles &assets, const std::string &output, const std::string &filename,
                 const std::string &target);
int worker_main(const std::vector<std::string> &args);
int build_from_worker_files(const std::vector<std::string> &args, const WorkerFiles &assets);
}
