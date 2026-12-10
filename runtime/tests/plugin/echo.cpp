#define TUREEN_PLUGIN_IMPLEMENTATION
#include "v1_baseline.h"

#include <new>

namespace {
struct Echo {
  const tureen_host_api *host;
  void *context;
};

tureen_status init(const tureen_host_api *host, void *context, void **state) {
  if (!host || host->abi_version != TUREEN_PLUGIN_ABI || host->struct_size < sizeof(*host))
    return TUREEN_UNSUPPORTED;
  if (!state || !host->complete) return TUREEN_INVALID_ARGUMENT;
  *state = new (std::nothrow) Echo{host, context};
  return *state ? TUREEN_OK : TUREEN_ERROR;
}

tureen_status call(void *state, uint64_t id, const char *, const uint8_t *json, size_t len) {
  auto *echo = static_cast<Echo *>(state);
  return echo->host->complete(echo->context, id, json, len);
}

void shutdown(void *state) { delete static_cast<Echo *>(state); }
}

extern "C" TUREEN_EXPORT const tureen_plugin_api *tureen_plugin_entry_v1(void) {
  static const tureen_plugin_api api{TUREEN_PLUGIN_ABI, sizeof(api), "echo", init, call, shutdown};
  return &api;
}
