/* E2 replay tool for the differential check: reads file paths from stdin,
 * prints one line per file: the response bytes, hex-encoded. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

size_t tureen_bridge_handle(const uint8_t *in, size_t len, uint8_t *out, size_t cap);

int main(void) {
  char path[4096];
  while (fgets(path, sizeof path, stdin)) {
    path[strcspn(path, "\n")] = 0;
    FILE *f = fopen(path, "rb");
    if (!f) { puts("ERR-OPEN"); continue; }
    fseek(f, 0, SEEK_END); long len = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *in = malloc(len ? len : 1);
    size_t got = fread(in, 1, len, f); fclose(f);
    size_t cap = got * 8 + 1024; uint8_t *out = malloc(cap);
    size_t n = tureen_bridge_handle(in, got, out, cap);
    for (size_t i = 0; i < n; i++) printf("%02x", out[i]);
    putchar('\n'); fflush(stdout);
    free(in); free(out);
  }
  return 0;
}
