#pragma once

#include "safety/checked.h"

namespace tureen::app {
using Arguments = safety::Span<char *const>;

inline Arguments arguments(int argc, char **argv) {
  if (argc < 0 || (!argv && argc)) safety::trap();
  // SAFETY: main supplies argc valid entries, excluding the null terminator.
  // Callers must use the current count after any in-place argument removal.
  TUREEN_UNSAFE_BEGIN("process argument vector");
  return Arguments::from_raw(argv, static_cast<std::size_t>(argc));
  TUREEN_UNSAFE_END();
}
}  // namespace tureen::app
