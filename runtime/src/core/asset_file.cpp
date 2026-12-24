// Shared local-file asset reader (P2). See asset_file.h.
#include "asset_file.h"
#include "../safety/checked.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "json.h"

namespace tureen::asset {

namespace fs = std::filesystem;

#if defined(_WIN32)
namespace {
int error_from_win32() {
  switch (GetLastError()) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND: return ENOENT;
    case ERROR_ACCESS_DENIED: return EACCES;
    case ERROR_DIRECTORY: return EISDIR;
    default: return EIO;
  }
}
}  // namespace
#endif

LocalFile::~LocalFile() {
#if defined(_WIN32)
  if (handle_) CloseHandle(static_cast<HANDLE>(handle_));
#else
  if (fd_ >= 0) ::close(fd_);
#endif
}

int LocalFile::open(const std::string &path) {
#if defined(_WIN32)
  fs::path p = fs::u8path(path);
  if (!p.is_absolute()) return EINVAL;
  // BACKUP_SEMANTICS lets CreateFileW open a directory; without it a
  // directory fails with ERROR_ACCESS_DENIED and would be reported as a
  // permission denial instead of the non-regular file it is.
  HANDLE h = CreateFileW(p.wstring().c_str(), GENERIC_READ,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN |
                             FILE_FLAG_BACKUP_SEMANTICS,
                         nullptr);
  if (h == INVALID_HANDLE_VALUE) return error_from_win32();
  BY_HANDLE_FILE_INFORMATION info{};
  if (!GetFileInformationByHandle(h, &info)) {
    int e = error_from_win32();
    CloseHandle(h);
    return e;
  }
  if (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
    CloseHandle(h);
    return ELOOP;
  }
  if (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
    CloseHandle(h);
    return EISDIR;
  }
  handle_ = h;
  size_ = (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
  return 0;
#else
  fs::path p = fs::u8path(path);
  if (!p.is_absolute()) return EINVAL;
  std::vector<std::string> parts;
  for (const auto &part : p.relative_path()) {
    std::string s = part.string();
    if (s.empty() || s == ".") continue;
    if (s == "..") return EACCES;
    parts.push_back(std::move(s));
  }
  if (parts.empty()) return EISDIR;
  int dir = ::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  if (dir < 0) return errno;
  for (size_t i = 0; i + 1 < parts.size(); i++) {
    int child = ::openat(dir, parts[i].c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    ::close(dir);
    if (child < 0) return errno;
    dir = child;
  }
  int fd = ::openat(dir, parts.back().c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
  ::close(dir);
  if (fd < 0) return errno;
  struct stat st;
  if (::fstat(fd, &st) != 0) {
    int e = errno;
    ::close(fd);
    return e;
  }
  if (!S_ISREG(st.st_mode)) {
    ::close(fd);
    return S_ISDIR(st.st_mode) ? EISDIR : EINVAL;
  }
  fd_ = fd;
  size_ = static_cast<uint64_t>(st.st_size);
  return 0;
#endif
}

bool LocalFile::read_into(uint64_t offset, uint8_t *out, size_t len) const {
  if (len == 0) return true;
  if (!out) return false;
  // SAFETY: the caller supplies len writable bytes for this synchronous read.
  // Every system call uses a subrange of that buffer.
  TUREEN_UNSAFE_BEGIN("caller-provided file read buffer");
  const auto buffer = safety::Span<uint8_t>::from_raw(out, len);
  TUREEN_UNSAFE_END();
  return read_buffer(offset, buffer);
}

// Read directly into either the PAL's byte buffer or the owning string.
template <class Byte>
bool LocalFile::read_buffer(uint64_t offset, safety::Span<Byte> buffer) const {
  static_assert(sizeof(Byte) == 1);
  const size_t len = buffer.size();
  if (offset > size_ || len > size_ - offset) return false;
  size_t done = 0;
#if defined(_WIN32)
  if (!handle_) return false;
  // The handle is synchronous (no FILE_FLAG_OVERLAPPED): Windows ignores an
  // OVERLAPPED offset on such a handle and uses the file pointer instead.
  // Each request owns its handle, so move the pointer per slice.
  HANDLE h = static_cast<HANDLE>(handle_);
  LARGE_INTEGER at{};
  at.QuadPart = static_cast<LONGLONG>(offset);
  if (!SetFilePointerEx(h, at, nullptr, FILE_BEGIN)) return false;
  while (done < len) {
    DWORD want = static_cast<DWORD>(std::min<size_t>(len - done, 1u << 20));
    DWORD got = 0;
    if (!ReadFile(h, safety::subspan(buffer, done, want).data(), want, &got, nullptr) || got != want) return false;
    done += got;
  }
#else
  if (fd_ < 0) return false;
  while (done < len) {
    auto tail = safety::subspan(buffer, done, len - done);
    ssize_t n = ::pread(fd_, tail.data(), tail.size(), static_cast<off_t>(offset + done));
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return false;
    done += static_cast<size_t>(n);
  }
#endif
  return true;
}

bool LocalFile::read(uint64_t offset, size_t len, std::string &out) const {
  out.assign(len, '\0');
  if (len == 0) return true;
  return read_buffer(offset, safety::Span<char>(out));
}

std::optional<std::string> canonical_path(const std::string &raw) {
  // URL query values are UTF-8; the policy engine compares them as text, so
  // reject anything it could not have produced. A backslash would be a
  // separator for the portable policy but a file name byte on POSIX.
  if (raw.empty() || raw.size() > 8192 || raw.find('\0') != std::string::npos) return std::nullopt;
  if (!json::valid_utf8(raw)) return std::nullopt;
#if !defined(_WIN32)
  if (raw.find('\\') != std::string::npos) return std::nullopt;
#endif
  std::error_code ec;
  fs::path p = fs::u8path(raw);
  if (!p.is_absolute()) return std::nullopt;
  fs::path c = fs::weakly_canonical(p, ec);
  if (ec) return std::nullopt;
#if !defined(_WIN32)
  if (c.native().find('\\') != std::string::npos) return std::nullopt;
#endif
  return c.u8string();
}

namespace {

bool range_number(std::string_view text, uint64_t &out) {
  if (text.empty() || text.size() > 20) return false;
  uint64_t n = 0;
  for (char c : text) {
    if (c < '0' || c > '9') return false;
    uint64_t digit = static_cast<uint64_t>(c - '0');
    if (n > (UINT64_MAX - digit) / 10) return false;
    n = n * 10 + digit;
  }
  out = n;
  return true;
}

}  // namespace

RangeKind parse_range(std::string_view s, uint64_t size, uint64_t &start, uint64_t &end) {
  if (s.empty()) return RangeKind::None;
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
  if (s.size() < 6) return RangeKind::Ignored;
  for (size_t i = 0; i < 6; i++)
    if (std::tolower(static_cast<unsigned char>(s[i])) != std::string_view("bytes=")[i]) return RangeKind::Ignored;
  s.remove_prefix(6);
  if (s.find(',') != std::string_view::npos) return RangeKind::Ignored;
  size_t dash = s.find('-');
  if (dash == std::string_view::npos) return RangeKind::Ignored;
  std::string_view first = s.substr(0, dash), last = s.substr(dash + 1);
  if (first.empty()) {
    uint64_t suffix = 0;
    if (!range_number(last, suffix)) return RangeKind::Ignored;
    if (suffix == 0 || size == 0) return RangeKind::Unsatisfiable;
    start = suffix >= size ? 0 : size - suffix;
    end = size - 1;
    return RangeKind::Satisfiable;
  }
  uint64_t from = 0;
  if (!range_number(first, from)) return RangeKind::Ignored;
  if (last.empty()) {
    if (from >= size) return RangeKind::Unsatisfiable;
    start = from;
    end = size - 1;
    return RangeKind::Satisfiable;
  }
  uint64_t to = 0;
  if (!range_number(last, to)) return RangeKind::Ignored;
  if (to < from) return RangeKind::Ignored;
  if (from >= size) return RangeKind::Unsatisfiable;
  start = from;
  end = std::min(to, size - 1);
  return RangeKind::Satisfiable;
}

Plan plan(uint64_t size, std::string_view range_header) {
  uint64_t start = 0, end = 0;
  RangeKind range = parse_range(range_header, size, start, end);
  if (range == RangeKind::Unsatisfiable) return Plan{416, 0, 0};
  if (range == RangeKind::Satisfiable) return Plan{206, start, end - start + 1};
  // A rangeless GET is a normal 200 for any size; clients such as WebKitGTK's
  // media loader start without Range. Large bodies are streamed, not buffered.
  return Plan{200, 0, size};
}

std::string slice_headers(const Plan &p, uint64_t size, std::string_view newline) {
  std::string out;
  if (p.status == 416) {
    out = "Content-Range: bytes */" + std::to_string(size);
    out += newline;
    out += "Content-Length: 0";
    out += newline;
    return out;
  }
  if (p.status == 206) {
    out = "Content-Range: bytes " + std::to_string(p.start) + "-" + std::to_string(p.start + p.length - 1) + "/" +
          std::to_string(size);
    out += newline;
  }
  out += "Content-Length: " + std::to_string(p.length);
  out += newline;
  return out;
}

int open_status(int err) { return err == EACCES || err == EPERM ? 403 : 404; }

}  // namespace tureen::asset
