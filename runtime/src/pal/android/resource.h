// WebView supplies neither a frame origin nor a body on intercepted requests.
// Only the message listener can authenticate a call; reserve every IPC path.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <utility>

#include "../../safety/handle.h"
#include "runtime.h"

namespace tureen::android {
// UI thread only. The opaque PAL token is never dereferenced. Keep the
// sequence across Activity restarts and fail closed rather than wrap.
template <class T>
class PendingReplies {
 public:
  T *add(std::unique_ptr<T> reply) {
    if (!reply || next_ == 0) return nullptr;
    auto token = safety::Handle<T>::from_value(next_++);
    replies_.emplace(token.value(), std::move(reply));
    return static_cast<T *>(token.to_context());
  }
  std::unique_ptr<T> take(T *token) {
    auto entry = replies_.extract(safety::Handle<T>::from_context(token).value());
    if (entry.empty()) return {};
    return std::move(entry.mapped());
  }
  void clear() { replies_.clear(); }

 private:
  std::uint64_t next_ = std::uint64_t{1} << 32;
  std::map<std::uint64_t, std::unique_ptr<T>> replies_;
};

inline bool public_asset(std::string_view url) {
  std::string path, query;
  if (!split_app_url(url, path, query) || path.rfind("/__tureen/", 0) == 0) return false;
  auto normalized = normalize_asset_path(path);
  return normalized && *normalized != "/__tureen" && normalized->rfind("/__tureen/", 0) != 0;
}
}  // namespace tureen::android
