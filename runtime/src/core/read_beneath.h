#pragma once

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <filesystem>
#include <iterator>
#include <optional>
#include <string>

namespace tureen {

// Open each component relative to the already-open parent: a concurrent
// rename after the directory walk must not redirect a read outside the project.
inline std::optional<std::string> read_beneath(const std::string &project, const std::filesystem::path &rel, size_t limit) {
  if (rel.empty() || rel.is_absolute() || rel.native().find('\0') != std::string::npos) return std::nullopt;
  for (const auto &part : rel)
    if (part == "..") return std::nullopt;
  int fd = ::open(project.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  for (auto it = rel.begin(); fd >= 0 && it != rel.end(); ++it) {
    int flags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
    if (std::next(it) != rel.end()) flags |= O_DIRECTORY;
    int next = ::openat(fd, it->c_str(), flags);
    ::close(fd);
    fd = next;
  }
  if (fd < 0) return std::nullopt;
  struct stat st {};
  std::optional<std::string> bytes;
  if (!::fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size >= 0 &&
      static_cast<uint64_t>(st.st_size) <= limit) {
    bytes.emplace();
    char buf[16384];
    for (;;) {
      ssize_t n = ::read(fd, buf, sizeof buf);
      if (!n) break;
      if (n < 0 && errno == EINTR) continue;
      if (n < 0 || static_cast<size_t>(n) > limit - bytes->size()) {
        bytes.reset();
        break;
      }
      bytes->append(buf, static_cast<size_t>(n));
    }
  }
  ::close(fd);
  return bytes;
}

}  // namespace tureen
