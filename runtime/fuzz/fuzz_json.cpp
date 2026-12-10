// Parser must never crash; accepted documents must round-trip exactly.
#include <cstdlib>

#include "json.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  using namespace tureen::json;
  std::string_view in(reinterpret_cast<const char *>(data), size);
  Limits lim;
  lim.max_depth = 64;
  ParseResult r = parse(in, lim);
  if (!r.ok()) return 0;
  std::string once = write(r.value);
  ParseResult again = parse(once, Limits{once.size() + 1, 64});
  if (!again.ok() || write(again.value) != once) std::abort();
  if (!valid_utf8(once)) std::abort();
  return 0;
}
