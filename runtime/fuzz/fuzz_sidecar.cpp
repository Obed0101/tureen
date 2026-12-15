// Sidecar protocol codec and plugin package parser (PLUGIN_SYSTEM.md).
// Input is 16 arbitrary header bytes followed by a control payload candidate.
// Invariants: no crash; accepted headers obey per-kind limits and round-trip;
// accepted control JSON is an object and re-encodes to a decodable frame;
// accepted plugin manifests/ops never crash and validate consistently.
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <string>

#include "plugin_model.h"
#include "sidecar_protocol.h"

using namespace tureen;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  using namespace sidecar;
  if (size >= kHeaderSize) {
    Header h;
    std::string error;
    if (decode_header(std::string_view(reinterpret_cast<const char *>(data), kHeaderSize), h, error)) {
      if (h.kind == kKindControl) {
        if (h.flags != 0 || h.stream != 0 || h.seq != 0 || h.length == 0 || h.length > kMaxControlBytes) std::abort();
      } else if (h.kind == kKindBinary) {
        if ((h.flags & ~kFlagLast) != 0 || h.stream == 0 || h.length > kMaxBinaryBytes) std::abort();
      } else {
        std::abort();
      }
      size_t avail = size - kHeaderSize;
      size_t want = static_cast<size_t>(h.length);
      if (want > avail) want = avail;
      std::string payload(reinterpret_cast<const char *>(data) + kHeaderSize, want);
      if (!(h.kind == kKindControl && payload.empty())) {
        std::string encoded = encode_frame(h.kind, h.flags, h.stream, h.seq, payload);
        Header again;
        if (!decode_header(std::string_view(encoded).substr(0, kHeaderSize), again, error) ||
            again.length != payload.size() || again.kind != h.kind || again.flags != h.flags ||
            again.stream != h.stream || again.seq != h.seq)
          std::abort();
      }
    }
    std::string_view rest(reinterpret_cast<const char *>(data) + kHeaderSize, size - kHeaderSize);
    json::Value msg;
    if (parse_control(rest, msg, error)) {
      if (!msg.is_object()) std::abort();
      std::string text = json::write(msg);
      json::Value again;
      if (!parse_control(text, again, error) || json::write(again) != text) std::abort();
    }
  }
  std::string_view raw(reinterpret_cast<const char *>(data), size);
  std::string err;
  if (auto m = plugin::parse_manifest(raw, err)) {
    if (m->name.empty() || m->version.empty() || m->abi < 1 || m->targets.empty()) std::abort();
  }
  if (auto ops = plugin::parse_ops(raw, "fuzz", err)) {
    for (const auto &op : ops->ops)
      if (op.op.rfind("fuzz.", 0) != 0 || op.permission.rfind("fuzz:", 0) != 0) std::abort();
  }
  return 0;
}
