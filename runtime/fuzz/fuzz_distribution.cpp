// Exercise the offline parsers; never connect to an input URL or install an artifact.
#include "http.h"
#include "minisign.h"
#include "store.h"
#include <cstdlib>

using namespace tureen::cli;
extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  std::string in(reinterpret_cast<const char *>(data), size), error, location;
  auto manifest = store::parse_artifact(in, error);
  if (manifest && manifest->raw != in) std::abort();
  Error lock_error;
  (void)store::parse_lockfile(in, lock_error);
  (void)store::parse_size(in);
  (void)http::valid_url(in);
  auto response = http::parse_response(in, 4096, location);
  if (response.body.size() > 4096) std::abort();
  (void)minisign::parse_public_key(in);
  (void)minisign::verify("fixture", in, {{std::string(8, 0), std::string(32, 0)}});
  return 0;
}
