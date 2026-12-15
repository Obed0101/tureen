#include "pack.h"

#include <algorithm>

namespace tureen::pack {
namespace {

constexpr std::string_view kMagic = "TUREENPK";
constexpr uint32_t kFormat1 = 1;
constexpr uint32_t kFormat2 = 2;
constexpr size_t kMaxPluginsBytes = 4u << 20;
constexpr size_t kEntryFixed = 1 + 8 + 8 + 8 + 32;

struct Reader {
  std::string_view b;
  size_t pos = 0;
  bool take(size_t n, std::string_view &out) {
    if (b.size() - pos < n) return false;
    out = b.substr(pos, n);
    pos += n;
    return true;
  }
  template <class T>
  bool num(T &v) {
    std::string_view s;
    if (!take(sizeof(T), s)) return false;
    v = 0;
    for (size_t i = 0; i < sizeof(T); i++) v |= static_cast<T>(static_cast<unsigned char>(s[i])) << (8 * i);
    return true;
  }
};

template <class T>
void put(std::string &out, T v) {
  for (size_t i = 0; i < sizeof(T); i++) out.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}

}  // namespace

bool valid_entry_path(std::string_view p) {
  if (p.empty() || p.size() > 1024 || p.front() == '/' || p.back() == '/') return false;
  size_t start = 0;
  for (;;) {
    size_t slash = p.find('/', start);
    std::string_view seg = p.substr(start, slash == std::string_view::npos ? std::string_view::npos : slash - start);
    if (seg.empty() || seg == "." || seg == "..") return false;
    if (slash == std::string_view::npos) break;
    start = slash + 1;
  }
  for (char c : p)
    if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f || c == '\\' || c == ':') return false;
  return true;
}

const Entry *Pack::find(std::string_view path) const {
  auto it = std::lower_bound(entries.begin(), entries.end(), path,
                             [](const Entry &e, std::string_view p) { return e.path < p; });
  return it != entries.end() && it->path == path ? &*it : nullptr;
}

std::optional<Pack> parse(std::string_view buf, std::string &error) {
  Reader r{buf};
  std::string_view magic, s;
  uint32_t format = 0, count = 0, mlen = 0;
  if (!r.take(kMagic.size(), magic) || magic != kMagic) {
    error = "not a Tureen asset pack";
    return std::nullopt;
  }
  if (!r.num(format) || (format != kFormat1 && format != kFormat2)) {
    error = "unsupported pack format";
    return std::nullopt;
  }
  if (!r.num(count) || count > kMaxEntries || !r.num(mlen) || !r.take(mlen, s)) {
    error = "truncated pack header";
    return std::nullopt;
  }
  Pack p;
  p.manifest = std::string(s);
  if (format == kFormat2) {
    uint32_t plen = 0;
    if (!r.num(plen) || plen > kMaxPluginsBytes || !r.take(plen, s)) {
      error = "truncated plugin registry in pack header";
      return std::nullopt;
    }
    p.plugins = std::string(s);
  }
  p.entries.reserve(std::min<size_t>(count, (buf.size() - r.pos) / (2 + kEntryFixed) + 1));
  for (uint32_t i = 0; i < count; i++) {
    Entry e;
    uint16_t plen = 0;
    uint8_t enc = 0;
    if (!r.num(plen) || !r.take(plen, s)) {
      error = "truncated pack index";
      return std::nullopt;
    }
    e.path = std::string(s);
    if (!valid_entry_path(e.path)) {
      error = "invalid path in pack index";
      return std::nullopt;
    }
    if (!p.entries.empty() && !(p.entries.back().path < e.path)) {
      error = "pack index is not sorted or has duplicates";
      return std::nullopt;
    }
    if (!r.num(enc) || enc > 1 || !r.num(e.offset) || !r.num(e.stored_size) || !r.num(e.size) || !r.take(32, s)) {
      error = "truncated or invalid pack index entry";
      return std::nullopt;
    }
    e.encoding = static_cast<Encoding>(enc);
    e.blake3 = std::string(s);
    if (e.size > kMaxEntrySize || (e.encoding == Encoding::Stored && e.stored_size != e.size)) {
      error = "invalid size in pack index";
      return std::nullopt;
    }
    p.entries.push_back(std::move(e));
  }
  p.data = buf.substr(r.pos);
  for (const Entry &e : p.entries)
    if (e.offset > p.data.size() || e.stored_size > p.data.size() - e.offset) {
      error = "pack entry outside the data section";
      return std::nullopt;
    }
  return p;
}

static std::optional<std::string> write_impl(std::string_view manifest, const std::string *plugins,
                                             std::vector<Input> inputs, std::string &error) {
  std::sort(inputs.begin(), inputs.end(), [](const Input &a, const Input &b) { return a.path < b.path; });
  for (size_t i = 0; i < inputs.size(); i++) {
    const Input &in = inputs[i];
    if (!valid_entry_path(in.path)) {
      error = "invalid asset path: " + in.path;
      return std::nullopt;
    }
    if (i && inputs[i - 1].path == in.path) {
      error = "duplicate asset path: " + in.path;
      return std::nullopt;
    }
    if (in.blake3.size() != 32 || in.size > kMaxEntrySize ||
        (in.encoding == Encoding::Stored && in.stored.size() != in.size)) {
      error = "invalid asset entry: " + in.path;
      return std::nullopt;
    }
  }
  if (inputs.size() > kMaxEntries || manifest.size() > UINT32_MAX) {
    error = "too many assets";
    return std::nullopt;
  }
  if (plugins && plugins->size() > kMaxPluginsBytes) {
    error = "plugin registry too large";
    return std::nullopt;
  }
  std::string out(kMagic);
  put<uint32_t>(out, plugins ? kFormat2 : kFormat1);
  put<uint32_t>(out, static_cast<uint32_t>(inputs.size()));
  put<uint32_t>(out, static_cast<uint32_t>(manifest.size()));
  out += manifest;
  if (plugins) {
    put<uint32_t>(out, static_cast<uint32_t>(plugins->size()));
    out += *plugins;
  }
  uint64_t offset = 0;
  for (const Input &in : inputs) {
    put<uint16_t>(out, static_cast<uint16_t>(in.path.size()));
    out += in.path;
    out.push_back(static_cast<char>(in.encoding));
    put<uint64_t>(out, offset);
    put<uint64_t>(out, in.stored.size());
    put<uint64_t>(out, in.size);
    out += in.blake3;
    offset += in.stored.size();
  }
  for (const Input &in : inputs) out += in.stored;
  return out;
}

std::optional<std::string> write(std::string_view manifest, std::vector<Input> inputs, std::string &error) {
  return write_impl(manifest, nullptr, std::move(inputs), error);
}

std::optional<std::string> write_v2(std::string_view manifest, std::string_view plugins,
                                    std::vector<Input> inputs, std::string &error) {
  std::string p(plugins);
  return write_impl(manifest, &p, std::move(inputs), error);
}

}  // namespace tureen::pack
