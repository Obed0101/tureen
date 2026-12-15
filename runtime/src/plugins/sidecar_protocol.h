// Sidecar protocol framing (specs/core/PLUGIN_SYSTEM.md#framing).
// Pure helpers shared by the supervisor and the fuzz target.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "json.h"

namespace tureen::sidecar {

constexpr size_t kHeaderSize = 16;
constexpr uint8_t kKindControl = 1;
constexpr uint8_t kKindBinary = 2;
constexpr uint8_t kFlagLast = 1;
constexpr uint32_t kMaxControlBytes = 1u << 20;
constexpr uint32_t kMaxBinaryBytes = 1u << 20;
constexpr uint32_t kMinChunkBytes = 4096;
constexpr uint32_t kDefaultChunkBytes = 65536;
constexpr uint32_t kDefaultWindow = 4;
constexpr uint32_t kMaxWindow = 16;
constexpr size_t kMaxStreams = 64;
constexpr size_t kMaxInflight = 1024;
constexpr uint32_t kHandshakeTimeoutMs = 5000;
constexpr uint32_t kStreamIdleMs = 60000;
constexpr uint32_t kShutdownGraceMs = 2000;
constexpr size_t kMaxBytesResult = 256u << 20;

struct Header {
  uint32_t length = 0;
  uint8_t kind = 0;
  uint8_t flags = 0;
  uint16_t reserved = 0;
  uint32_t stream = 0;
  uint32_t seq = 0;
};

// Encodes one frame (header + payload). The caller enforces size limits.
std::string encode_frame(uint8_t kind, uint8_t flags, uint32_t stream, uint32_t seq, std::string_view payload);

// Validates a 16-byte header and the per-kind limits before any allocation.
bool decode_header(std::string_view bytes, Header &out, std::string &error);

// Strict UTF-8 JSON object with depth <= 64, duplicate keys rejected, no
// trailing bytes. Parser limits are fixed by the protocol.
bool parse_control(std::string_view payload, json::Value &out, std::string &error);

}  // namespace tureen::sidecar
