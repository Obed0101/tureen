#pragma once

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <string.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <array>
#include <cerrno>
#include <cstdint>
#include <filesystem>
#include <iterator>
#include <optional>
#include <string>

namespace tureen {

#if defined(_WIN32)
// The path of what `path` opens, with links resolved (C:\dir\file).
inline std::optional<std::string> final_path(const std::string &path) {
  HANDLE h = CreateFileA(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (h == INVALID_HANDLE_VALUE) return std::nullopt;
  std::string buf(32768, '\0');
  DWORD n = GetFinalPathNameByHandleA(h, buf.data(), static_cast<DWORD>(buf.size()), FILE_NAME_NORMALIZED);
  CloseHandle(h);
  if (!n || n >= buf.size()) return std::nullopt;
  buf.resize(n);
  if (buf.rfind("\\\\?\\UNC\\", 0) == 0) return "\\\\" + buf.substr(8);
  if (buf.rfind("\\\\?\\", 0) == 0) return buf.substr(4);
  return buf;
}

// Opens the file itself, never a link, and accepts it only if the path of
// the open handle is exactly project\rel: a link or a junction anywhere on
// the way, or a rename after the check, cannot redirect the read.
inline std::optional<std::string> read_beneath(const std::string &project, const std::filesystem::path &rel, size_t limit) {
  if (rel.empty() || rel.is_absolute() || rel.has_root_name() || rel.native().find(L'\0') != std::wstring::npos)
    return std::nullopt;
  std::string relative;
  for (const auto &part : rel) {
    std::string s = part.string();
    if (s == ".." || s == "." || s.empty() || s.find(':') != std::string::npos) return std::nullopt;
    relative += (relative.empty() ? "" : "\\") + s;
  }
  auto root = final_path(project);
  if (!root) return std::nullopt;
  std::string expected = *root + (root->back() == '\\' ? "" : "\\") + relative;
  HANDLE f = CreateFileA(expected.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (f == INVALID_HANDLE_VALUE) return std::nullopt;
  std::optional<std::string> bytes;
  BY_HANDLE_FILE_INFORMATION info{};
  std::string got(32768, '\0');
  DWORD n = GetFinalPathNameByHandleA(f, got.data(), static_cast<DWORD>(got.size()), FILE_NAME_NORMALIZED);
  if (n && n < got.size()) got.resize(n);
  else got.clear();
  if (got.rfind("\\\\?\\UNC\\", 0) == 0) got = "\\\\" + got.substr(8);
  else if (got.rfind("\\\\?\\", 0) == 0) got = got.substr(4);
  uint64_t size = 0;
  if (GetFileInformationByHandle(f, &info)) size = (uint64_t(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
  bool regular = info.dwFileAttributes &&
                 !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE));
  if (regular && GetFileType(f) == FILE_TYPE_DISK && got.size() == expected.size() &&
      _stricmp(got.c_str(), expected.c_str()) == 0 && size <= limit) {
    auto &content = bytes.emplace();
    std::array<char, 16384> buf;
    for (;;) {
      DWORD r = 0;
      if (!ReadFile(f, buf.data(), static_cast<DWORD>(buf.size()), &r, nullptr)) {
        bytes.reset();
        break;
      }
      if (!r) break;
      if (r > limit - content.size()) {
        bytes.reset();
        break;
      }
      content.append(buf.data(), r);
    }
  }
  CloseHandle(f);
  return bytes;
}
#else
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
    auto &content = bytes.emplace();
    std::array<char, 16384> buf;
    for (;;) {
      ssize_t n = ::read(fd, buf.data(), buf.size());
      if (!n) break;
      if (n < 0 && errno == EINTR) continue;
      if (n < 0 || static_cast<size_t>(n) > limit - content.size()) {
        bytes.reset();
        break;
      }
      content.append(buf.data(), static_cast<size_t>(n));
    }
  }
  ::close(fd);
  return bytes;
}
#endif

}  // namespace tureen
