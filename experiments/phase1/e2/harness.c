/* E2 libFuzzer harness, shared by both implementations (C ABI). The bridge
 * must answer every input of up to 1 MiB with a non-empty response. */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

size_t tureen_bridge_handle(const uint8_t *in, size_t len, uint8_t *out, size_t cap);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  size_t cap = size * 8 + 1024;
  uint8_t *out = malloc(cap);
  size_t n = tureen_bridge_handle(data, size, out, cap);
  if (n == 0 || n > cap || memcmp(out, "{\"id\":", 6) != 0) abort();
  free(out);
  return 0;
}
