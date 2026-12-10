#pragma once

#include <istream>
#include <limits>
#include <string>

namespace tureen::cli {

enum class Frame { End, Ready, TooLarge };

inline Frame read_mcp_frame(std::istream &in, std::string &line, size_t limit) {
  line.clear();
  for (int c; (c = in.get()) != std::char_traits<char>::eof();) {
    if (c == '\n') return Frame::Ready;
    if (line.size() == limit) {
      in.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
      return Frame::TooLarge;
    }
    line.push_back(static_cast<char>(c));
  }
  return line.empty() ? Frame::End : Frame::Ready;
}

}  // namespace tureen::cli
