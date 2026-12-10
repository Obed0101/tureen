// WebView supplies neither a frame origin nor a body on intercepted requests.
// Only the message listener can authenticate a call; reserve every IPC path.
#pragma once

#include "runtime.h"

namespace tureen::android {
inline bool public_asset(std::string_view url) {
  std::string path, query;
  if (!split_app_url(url, path, query) || path.rfind("/__tureen/", 0) == 0) return false;
  auto normalized = normalize_asset_path(path);
  return normalized && *normalized != "/__tureen" && normalized->rfind("/__tureen/", 0) != 0;
}
}  // namespace tureen::android
