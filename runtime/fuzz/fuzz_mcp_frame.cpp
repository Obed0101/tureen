#include <cstdint>
#include <cstdlib>
#include <sstream>

#include "../../cli/src/mcp_frame.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  using namespace tureen::cli;
  std::istringstream input(std::string(reinterpret_cast<const char *>(data), size));
  std::string line;
  while (read_mcp_frame(input, line, 128) != Frame::End)
    if (line.size() > 128) std::abort();
  return 0;
}
