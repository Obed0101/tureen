#include "std_modules.h"
extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  tureen::StdContext ctx;
  ctx.app.id = "dev.tureen.app";
  ctx.app.version = "1.0.0";
  (void)tureen::mod::valid_update_manifest(std::string(reinterpret_cast<const char *>(data), size), ctx);
  return 0;
}
