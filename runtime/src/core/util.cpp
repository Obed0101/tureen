// URL, path and name helpers used by the scheme handler and the bridge.
#include <array>
#include <cstring>

#include "runtime.h"

namespace tureen {

bool valid_op_name(std::string_view op) {
  if (op.empty() || op.size() > 128) return false;
  int segments = 0;
  bool start = true;
  for (char c : op) {
    if (c == '.') {
      if (start) return false;
      start = true;
      continue;
    }
    bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    bool digit = c >= '0' && c <= '9';
    if (start) {
      if (!letter) return false;
      start = false;
      segments++;
    } else if (!letter && !digit && c != '_') {
      return false;
    }
  }
  return !start && segments >= 2;
}

static int hex_digit(char h) {
  if (h >= '0' && h <= '9') return h - '0';
  if (h >= 'a' && h <= 'f') return h - 'a' + 10;
  if (h >= 'A' && h <= 'F') return h - 'A' + 10;
  return -1;
}

std::optional<std::string> percent_decode(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); i++) {
    char c = s[i];
    if (c != '%') {
      out.push_back(c);
      continue;
    }
    if (s.size() - i < 3) return std::nullopt;
    int a = hex_digit(s[i + 1]), b = hex_digit(s[i + 2]);
    if (a < 0 || b < 0) return std::nullopt;
    out.push_back(static_cast<char>(a * 16 + b));
    i += 2;
  }
  return out;
}

std::optional<std::string> normalize_asset_path(std::string_view path) {
  auto decoded = percent_decode(path);
  if (!decoded) return std::nullopt;
  const std::string &p = *decoded;
  if (p.empty() || p[0] != '/') return std::nullopt;
  std::string out;
  size_t i = 1;
  while (i <= p.size()) {
    size_t j = p.find('/', i);
    if (j == std::string::npos) j = p.size();
    const auto seg = std::string_view(p).substr(i, j - i);
    if (seg == "..") return std::nullopt;
    if (!seg.empty() && seg != ".") {
      for (char c : seg)
        if (c == '\0' || c == '\\') return std::nullopt;
      out.push_back('/');
      out.append(seg);
    }
    i = j + 1;
  }
  if (out.empty() || p.back() == '/') out += "/index.html";
  if (!json::valid_utf8(out)) return std::nullopt;
  return out;
}

bool split_app_url(std::string_view url, std::string &path, std::string &query) {
  constexpr std::string_view kPrefix = "tureen://app/";
  if (url.size() < kPrefix.size() || url.substr(0, kPrefix.size()) != kPrefix) return false;
  std::string_view rest = url.substr(kPrefix.size() - 1);
  size_t hash = rest.find('#');
  if (hash != std::string_view::npos) rest = rest.substr(0, hash);
  size_t q = rest.find('?');
  path.assign(rest.substr(0, q));
  query.assign(q == std::string_view::npos ? std::string_view{} : rest.substr(q + 1));
  return true;
}

std::optional<std::string> query_param(std::string_view query, std::string_view key) {
  while (!query.empty()) {
    size_t amp = query.find('&');
    std::string_view kv = query.substr(0, amp);
    query = amp == std::string_view::npos ? std::string_view{} : query.substr(amp + 1);
    size_t eq = kv.find('=');
    if (kv.substr(0, eq) == key)
      return percent_decode(eq == std::string_view::npos ? std::string_view{} : kv.substr(eq + 1));
  }
  return std::nullopt;
}

const char *mime_for_path(std::string_view path) {
  size_t slash = path.rfind('/');
  size_t dot = path.rfind('.');
  std::string_view ext;
  if (dot != std::string_view::npos && (slash == std::string_view::npos || dot > slash)) ext = path.substr(dot + 1);
  struct M {
    const char *ext, *mime;
  };
  static constexpr std::array<M, 33> kTable{{
      {"html", "text/html"},       {"js", "text/javascript"},    {"mjs", "text/javascript"},
      {"css", "text/css"},         {"json", "application/json"}, {"svg", "image/svg+xml"},
      {"png", "image/png"},        {"jpg", "image/jpeg"},        {"jpeg", "image/jpeg"},
      {"gif", "image/gif"},        {"webp", "image/webp"},       {"avif", "image/avif"},
      {"ico", "image/x-icon"},     {"wasm", "application/wasm"}, {"woff", "font/woff"},
      {"woff2", "font/woff2"},     {"ttf", "font/ttf"},          {"txt", "text/plain"},
      {"map", "application/json"}, {"xml", "application/xml"},   {"mp4", "video/mp4"},
      {"webm", "video/webm"},      {"mp3", "audio/mpeg"},        {"wav", "audio/wav"},
      {"m4a", "audio/mp4"},        {"aac", "audio/aac"},         {"ogg", "audio/ogg"},
      {"oga", "audio/ogg"},        {"opus", "audio/ogg"},        {"flac", "audio/flac"},
      {"mov", "video/quicktime"},  {"m4v", "video/mp4"},         {"mkv", "video/x-matroska"},
  }};
  for (const auto &m : kTable)
    if (ext == m.ext) return m.mime;
  return "application/octet-stream";
}

}  // namespace tureen
