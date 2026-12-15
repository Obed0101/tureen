#include "sidecar_protocol.h"

namespace tureen::sidecar {

namespace {

void put32(std::string &out, uint32_t v) {
  for (int i = 0; i < 4; i++) out.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}
void put16(std::string &out, uint16_t v) {
  for (int i = 0; i < 2; i++) out.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}
uint32_t get32(std::string_view s, size_t off) {
  uint32_t v = 0;
  for (int i = 0; i < 4; i++) v |= static_cast<uint32_t>(static_cast<unsigned char>(s[off + i])) << (8 * i);
  return v;
}
uint16_t get16(std::string_view s, size_t off) {
  return static_cast<uint16_t>(static_cast<unsigned char>(s[off]) |
                               (static_cast<unsigned char>(s[off + 1]) << 8));
}

}  // namespace

std::string encode_frame(uint8_t kind, uint8_t flags, uint32_t stream, uint32_t seq, std::string_view payload) {
  std::string out;
  out.reserve(kHeaderSize + payload.size());
  put32(out, static_cast<uint32_t>(payload.size()));
  out.push_back(static_cast<char>(kind));
  out.push_back(static_cast<char>(flags));
  put16(out, 0);
  put32(out, stream);
  put32(out, seq);
  out.append(payload.data(), payload.size());
  return out;
}

bool decode_header(std::string_view bytes, Header &out, std::string &error) {
  if (bytes.size() != kHeaderSize) {
    error = "header must be 16 bytes";
    return false;
  }
  Header h;
  h.length = get32(bytes, 0);
  h.kind = static_cast<uint8_t>(bytes[4]);
  h.flags = static_cast<uint8_t>(bytes[5]);
  h.reserved = get16(bytes, 6);
  h.stream = get32(bytes, 8);
  h.seq = get32(bytes, 12);
  if (h.reserved != 0) {
    error = "reserved header field is not zero";
    return false;
  }
  if (h.kind == kKindControl) {
    if (h.flags != 0 || h.stream != 0 || h.seq != 0) {
      error = "control frame has non-zero flags, stream or seq";
      return false;
    }
    if (h.length == 0 || h.length > kMaxControlBytes) {
      error = "control frame has an invalid length";
      return false;
    }
  } else if (h.kind == kKindBinary) {
    if ((h.flags & ~kFlagLast) != 0) {
      error = "binary frame has unknown flags";
      return false;
    }
    if (h.stream == 0) {
      error = "binary frame has stream 0";
      return false;
    }
    if (h.length > kMaxBinaryBytes) {
      error = "binary frame is larger than the hard limit";
      return false;
    }
  } else {
    error = "unknown frame kind";
    return false;
  }
  out = h;
  return true;
}

bool parse_control(std::string_view payload, json::Value &out, std::string &error) {
  if (payload.empty() || payload.size() > kMaxControlBytes) {
    error = "control payload is empty or too large";
    return false;
  }
  if (!json::valid_utf8(payload)) {
    error = "control payload is not valid UTF-8";
    return false;
  }
  json::Limits lim;
  lim.max_bytes = kMaxControlBytes;
  lim.max_depth = 64;
  auto pr = json::parse(payload, lim);
  if (!pr.ok()) {
    error = pr.error == json::ParseError::DuplicateKey ? "duplicate key in control JSON"
            : pr.error == json::ParseError::TooDeep  ? "control JSON is too deep"
            : pr.error == json::ParseError::TooLarge ? "control JSON is too large"
                                                     : "invalid control JSON";
    return false;
  }
  if (!pr.value.is_object()) {
    error = "control message is not an object";
    return false;
  }
  out = std::move(pr.value);
  return true;
}

}  // namespace tureen::sidecar
