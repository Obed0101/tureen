// No filesystem or GUI: validate an arbitrary replay document.
#include "../../cli/src/test_runner.h"
extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  auto p = tureen::json::parse({reinterpret_cast<const char *>(data), size});
  if (p.ok()) tureen::cli::testing::valid_tape(p.value);
  return 0;
}
