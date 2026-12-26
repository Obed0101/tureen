// Reads only regular .js.map sidecars beneath the configured frontend root.
// No symlinks (including intermediate directories), remote fetches, source
// content, or disk paths supplied by the map.
#pragma once
#include <charconv>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include "source_map.h"

namespace tureen::cli {
inline std::string console_location(const std::string &root, const std::string &base, std::string_view frame) {
  if (base.empty() || frame.substr(0, base.size()) != base || frame.size() <= base.size() || frame[base.size()] != '/')
    return {};
  frame.remove_prefix(base.size() + 1);
  auto take_number = [&](int &n) {
    auto p = frame.rfind(':');
    if (p == frame.npos) return false;
    auto digits = frame.substr(p + 1);
    if (digits.empty()) return false;
    const char *end = digits.substr(digits.size()).data();
    auto r = std::from_chars(&digits.front(), end, n);
    if (r.ec != std::errc() || r.ptr != end || n <= 0) return false;
    frame = frame.substr(0, p);
    return true;
  };
  int line = 0, col = 0;
  if (!take_number(col) || !take_number(line)) return {};
  frame = frame.substr(0, frame.find_first_of("?#"));
  if (frame.size() < 4 || frame.size() > 1024 || frame.substr(frame.size()-3) != ".js") return {};
  int fd = ::open(root.c_str(), O_DIRECTORY | O_CLOEXEC | O_RDONLY);
  if (fd < 0) return {};
  while (!frame.empty()) {
    auto slash = frame.find('/');
    auto part = frame.substr(0, slash);
    if (part.empty() || part.front() == '.' || part.find('\0') != part.npos) { ::close(fd); return {}; }
    bool last = slash == frame.npos;
    auto leaf = std::string(part) + (last ? ".map" : "");
    int child = ::openat(fd, leaf.c_str(), O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK | O_RDONLY | (last ? 0 : O_DIRECTORY));
    ::close(fd);
    if (child < 0) return {};
    fd = child;
    if (last) break;
    frame.remove_prefix(slash + 1);
  }
  struct stat st{};
  std::string bytes;
  if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size <= (256 << 10)) {
    bytes.resize(static_cast<size_t>(st.st_size));
    size_t pos = 0;
    while (pos < bytes.size()) {
      auto n = ::read(fd, &bytes[pos], bytes.size()-pos);
      if (n <= 0) { bytes.clear(); break; }
      pos += static_cast<size_t>(n);
    }
  }
  ::close(fd);
  return mapped_location(bytes, line, col).value_or("");
}
}  // namespace tureen::cli
