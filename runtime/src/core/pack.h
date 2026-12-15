// Asset pack: the frontend files and tureen.json of a built app, read by the
// release runtime (specs/core/RUNTIME_DISTRIBUTION.md#asset-packing).
//
// Layout, all integers little endian:
//   "TUREENPK"            8 bytes magic
//   u32 format            1 (no plugin registry) or 2 (adds plugin registry)
//   u32 entry count
//   u32 manifest length   tureen.json as written by the developer (JSONC)
//   manifest bytes
//   [format 2] u32 plugin registry length, canonical registry JSON bytes
//   entries, sorted by path, unique:
//     u16 path length, path bytes (no leading slash)
//     u8  encoding (0 stored, 1 zstd frame)
//     u64 offset in the data section, u64 stored size, u64 original size
//     32 bytes BLAKE3 of the original bytes (checked by `tureen cache` tools,
//     not by the runtime)
//   data section
// The writer takes already encoded bytes: compression happens in the CLI.
// No timestamps, fixed order: identical input gives identical bytes.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tureen::pack {

enum class Encoding : uint8_t { Stored = 0, Zstd = 1 };

struct Entry {
  std::string path;
  Encoding encoding = Encoding::Stored;
  uint64_t offset = 0, stored_size = 0, size = 0;
  std::string blake3;  // 32 raw bytes
};

struct Pack {
  std::string manifest;
  std::string plugins;         // canonical plugin registry JSON (format 2), empty for format 1
  std::vector<Entry> entries;  // sorted by path
  std::string_view data;       // data section, points into the parsed buffer

  const Entry *find(std::string_view path) const;
  std::string_view stored(const Entry &e) const { return data.substr(e.offset, e.stored_size); }
};

constexpr uint64_t kMaxEntrySize = 256u << 20;  // per file, after decoding
constexpr uint32_t kMaxEntries = 100000;

// Parses and bounds-checks a pack held in `buf` (which must outlive the
// result). Paths must be relative, use '/', and contain no "." or ".."
// segments, backslashes or control characters.
std::optional<Pack> parse(std::string_view buf, std::string &error);

struct Input {
  std::string path;
  Encoding encoding;
  std::string stored;  // encoded bytes
  uint64_t size;       // original size
  std::string blake3;  // 32 raw bytes
};

// Sorts the inputs and writes a format 1 pack. Fails on duplicate or invalid paths.
std::optional<std::string> write(std::string_view manifest, std::vector<Input> inputs, std::string &error);
// Writes a format 2 pack carrying the canonical plugin registry JSON.
std::optional<std::string> write_v2(std::string_view manifest, std::string_view plugins,
                                    std::vector<Input> inputs, std::string &error);

bool valid_entry_path(std::string_view p);

}  // namespace tureen::pack
