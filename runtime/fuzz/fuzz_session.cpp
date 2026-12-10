// No descriptors, registry access, child processes or tool dispatch.
#include "session_decode.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  using namespace tureen::cli;
  std::string in(reinterpret_cast<const char *>(data), size);
  Error error;
  (void)parse_session_info(in);
  (void)parse_session_reply(in, error);
  (void)decode_screenshot(in);
  return 0;
}
