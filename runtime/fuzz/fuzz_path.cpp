// URL and asset path helpers: no traversal can survive normalization.
#include <cstdlib>

#include "runtime.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  std::string_view in(reinterpret_cast<const char *>(data), size);
  if (auto p = tureen::normalize_asset_path(in)) {
    if (p->empty() || (*p)[0] != '/') std::abort();
    if (p->find("/../") != std::string::npos || p->find('\\') != std::string::npos) std::abort();
    if (p->find('\0') != std::string::npos || p->find("//") != std::string::npos) std::abort();
    if (p->size() >= 3 && p->compare(p->size() - 3, 3, "/..") == 0) std::abort();
    if (tureen::normalize_asset_path(*p) != p && p->find('%') == std::string::npos) std::abort();
  }
  std::string path, query;
  if (tureen::split_app_url(in, path, query)) {
    if (path.empty() || path[0] != '/' || path.find('#') != std::string::npos) std::abort();
    (void)tureen::query_param(query, "env");
  }
  (void)tureen::valid_op_name(in);
  (void)tureen::mime_for_path(in);
  return 0;
}
