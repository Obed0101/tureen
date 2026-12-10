#include "migrate.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  if (size > 4096) return 0;
  std::string src(reinterpret_cast<const char *>(data),size);
  for (bool tauri : {false,true}) {
    tureen::cli::migration::Plan p;
    tureen::cli::migration::source(p,"source.js",src,tauri,true);
  }
  return 0;
}
