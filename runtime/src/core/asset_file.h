// Shared local-file asset reader (P2): path resolution, handle-relative
// opening without following symlinks, byte-range parsing and the in-memory
// body threshold. Used by the app scheme route and by the dev-only loopback
// fallback.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace tureen::safety {
template <class T>
class Span;
}

namespace tureen::asset {

// Responses up to this size are buffered; larger ones are streamed from the
// file in bounded chunks.
inline constexpr uint64_t kMaxBody = 16u << 20;

// Opens a canonical, absolute path. Directories, symlinks and other
// non-regular files are rejected. The handle stays open until destruction.
class LocalFile {
 public:
  LocalFile() = default;
  LocalFile(const LocalFile &) = delete;
  LocalFile &operator=(const LocalFile &) = delete;
  ~LocalFile();

  // Returns 0 on success, else an errno-style value (EACCES, ENOENT, ...).
  int open(const std::string &path);
  bool read(uint64_t offset, size_t len, std::string &out) const;
  bool read_into(uint64_t offset, uint8_t *out, size_t len) const;
  uint64_t size() const { return size_; }

 private:
  template <class Byte>
  bool read_buffer(uint64_t offset, safety::Span<Byte> buffer) const;

#if defined(_WIN32)
  void *handle_ = nullptr;
#else
  int fd_ = -1;
#endif
  uint64_t size_ = 0;
};

// Resolves a URL query value to a canonical absolute path. Returns nullopt
// for relative paths, invalid UTF-8, NUL bytes, backslashes on POSIX and
// unresolvable paths.
std::optional<std::string> canonical_path(const std::string &raw);

enum class RangeKind { None, Satisfiable, Unsatisfiable, Ignored };

// Parses one byte range. Malformed or multi-range headers are ignored
// (serve the whole file); a syntactically valid range that cannot be
// satisfied by `size` is reported separately.
RangeKind parse_range(std::string_view header, uint64_t size, uint64_t &start, uint64_t &end);

// A response slice after Range parsing.
struct Plan {
  int status = 200;    // 200, 206 or 416
  uint64_t start = 0;  // first byte of the body
  uint64_t length = 0; // body length (0 for 416)
};

// Decides the status and the exact slice for one response. A rangeless
// request for a file of any size is a 200; only an unsatisfiable range is
// refused with 416. Callers stream bodies above kMaxBody.
Plan plan(uint64_t size, std::string_view range_header);

// Content-Range and Content-Length lines for the plan, with `newline`
// between lines (the scheme uses "\n", HTTP uses "\r\n").
std::string slice_headers(const Plan &p, uint64_t size, std::string_view newline = "\n");

// HTTP-ish status for a failed open: permission errors are 403, everything
// else is 404.
int open_status(int err);

}  // namespace tureen::asset
