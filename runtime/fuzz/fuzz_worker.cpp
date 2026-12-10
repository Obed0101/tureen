#include "worker_job.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  try {
    tureen::cli::worker::parse_job(std::string(reinterpret_cast<const char *>(data), size));
  } catch (const std::runtime_error &) {}
  return 0;
}
