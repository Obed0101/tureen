#pragma once

#include <cstdint>
#include <vector>

#include "../../safety/checked.h"

namespace tureen::gtk {

// GdkPixbuf may omit padding after the last row. Validate the layout before
// changing the existing icon or allocating from untrusted image dimensions.
inline bool tray_pixels(safety::Span<const uint8_t> pixels, size_t width, size_t height, size_t stride,
                        std::vector<uint8_t> &argb) {
  if (!width || !height || width > stride / 4) return false;
  const size_t row = width * 4;
  if (pixels.size() < row || height - 1 > (pixels.size() - row) / stride) return false;
  argb.resize(row * height);
  size_t dst = 0;
  for (size_t y = 0; y < height; ++y) {
    auto src = safety::subspan(pixels, y * stride, row);
    for (size_t x = 0; x < row; x += 4) {
      argb[dst++] = safety::at(src, x + 3);
      argb[dst++] = safety::at(src, x);
      argb[dst++] = safety::at(src, x + 1);
      argb[dst++] = safety::at(src, x + 2);
    }
  }
  return true;
}

}  // namespace tureen::gtk
