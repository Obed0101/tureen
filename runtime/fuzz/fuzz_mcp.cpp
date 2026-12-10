// Exercise the same bounded JSON parser and argument validation as tools/call.
// Never dispatch: a fuzz input cannot invoke a command or open a session.
#include "../../cli/src/agent_catalog.h"
#include <cstdint>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  auto p = tureen::json::parse({reinterpret_cast<const char *>(data), size});
  if (p.ok()) {
    static const auto tools = tureen::cli::catalog::tools();
    for (const auto &t : tools) (void)tureen::cli::catalog::invalid(p.value, t.input);
  }
  return 0;
}
