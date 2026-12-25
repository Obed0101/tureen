// Looks up a one-based engine location in a flat v3 source map. Returns
// a display location only; never opens a path or URL named by the map.
#pragma once
#include <optional>
#include <array>
#include "json.h"

namespace tureen::cli {
inline std::optional<std::string> mapped_location(std::string_view input, int line, int col) {
  if (line < 1 || col < 1 || input.size() > (256u << 10)) return {};
  auto map = json::parse(input);
  if (!map.ok()) return {};
  auto ver = map.value.get("version"), sources = map.value.get("sources"), m = map.value.get("mappings");
  if (!ver || ver->as_int() != 3 || !sources || !sources->is_array() || !m || !m->is_string()) return {};
  std::string_view s = m->text();
  constexpr std::string_view base64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  int current = 1;
  int64_t gen = 0, src = 0, original = 0, column = 0;
  std::optional<std::string> hit;
  while (!s.empty()) {
    if (s.front() == ';') {
      if (current++ == line) break;
      gen = 0;
      s.remove_prefix(1);
      continue;
    }
    size_t count = 0;
    std::array<int64_t, 5> fields{};
    while (!s.empty() && s.front() != ',' && s.front() != ';') {
      if (count == fields.size()) return {};
      uint64_t n = 0;
      for (unsigned shift = 0;; shift += 5) {
        if (s.empty() || shift > 30) return {};
        size_t digit = base64.find(s.front());
        if (digit == base64.npos) return {};
        s.remove_prefix(1);
        n |= static_cast<uint64_t>(digit & 31) << shift;
        if (!(digit & 32)) break;
      }
      if (n > UINT32_MAX || n == 1) return {};
      fields.at(count++) = (n & 1 ? -1 : 1) * static_cast<int64_t>(n >> 1);
    }
    if (count != 1 && count != 4 && count != 5) return {};
    gen += fields[0];
    src += fields[1];
    original += fields[2];
    column += fields[3];
    if (gen < 0 || original < 0 || column < 0 || src < 0) return {};
    if (current == line && gen <= col - 1) {
      hit.reset();
      if (count > 1) {
        if (static_cast<size_t>(src) >= sources->items().size()) return {};
        auto &file = sources->items()[src];
        if (!file.is_string() || file.text().size() > 1024) return {};
        auto name = file.text().substr(0, file.text().find_first_of("?#"));
        auto slash = name.find_last_of("/\\");
        // A map can contain an absolute build path. Show only the source basename.
        hit = name.substr(slash == name.npos ? 0 : slash + 1) + ":" + std::to_string(original + 1) +
              ":" + std::to_string(column + 1);
      }
    }
    if (!s.empty() && s.front() == ',') s.remove_prefix(1);
  }
  return hit;
}
}  // namespace tureen::cli
