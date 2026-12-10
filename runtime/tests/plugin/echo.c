#define TUREEN_PLUGIN_IMPLEMENTATION
#include "tureen/plugin.h"
#include <stdlib.h>

struct echo_state { const tureen_host_api *host; void *ctx; };
static tureen_status init(const tureen_host_api *host, void *ctx, void **state) {
  if (!host || host->abi_version != 1 || host->struct_size < offsetof(tureen_host_api, log) + sizeof(host->log))
    return TUREEN_UNSUPPORTED;
  if (!state || !host->complete) return TUREEN_INVALID_ARGUMENT;
  struct echo_state *s = malloc(sizeof(*s));
  if (!s) return TUREEN_ERROR;
  s->host = host;
  s->ctx = ctx;
  *state = s;
  return TUREEN_OK;
}
static tureen_status call(void *state, uint64_t id, const char *op, const uint8_t *args, size_t len) {
  struct echo_state *s = state;
  return s->host->complete(s->ctx, id, args, len);
}
static void shutdown(void *state) { free(state); }

TUREEN_EXPORT const tureen_plugin_api *tureen_plugin_entry_v1(void) {
  static const tureen_plugin_api api = {1, sizeof(api), "echo", init, call, shutdown};
  return &api;
}
