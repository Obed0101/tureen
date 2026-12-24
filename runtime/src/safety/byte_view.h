#pragma once

#include <cstdint>
#include <string_view>
#include <type_traits>

#include "annotations.h"
#include "unsafe.h"

namespace tureen::safety {

static_assert(std::is_same_v<uint8_t, unsigned char>);

inline const uint8_t *pal_data(std::string_view bytes TUREEN_LIFETIMEBOUND) {
  // SAFETY: unsigned char may inspect the representation. The caller keeps
  // the string alive until the consuming PAL call returns.
  TUREEN_UNSAFE_BEGIN("outgoing PAL byte view");
  return reinterpret_cast<const uint8_t *>(bytes.data());
  TUREEN_UNSAFE_END();
}

inline std::string_view pal_bytes(const uint8_t *data TUREEN_LIFETIMEBOUND, std::size_t len) {
  if (!data || !len) return {};
  // SAFETY: char may alias the len live bytes supplied by the PAL. The view
  // must not outlive the callback or request that owns the buffer.
  TUREEN_UNSAFE_BEGIN("incoming PAL byte view");
  return std::string_view(reinterpret_cast<const char *>(data), len);
  TUREEN_UNSAFE_END();
}

}  // namespace tureen::safety
