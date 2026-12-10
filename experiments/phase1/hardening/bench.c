/* Bridge throughput: reads input file paths from stdin, loads them into
 * memory, then calls tureen_bridge_handle over all inputs in a loop for about
 * 1.5 s, five times. Prints one JSON line with the median time per call. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

size_t tureen_bridge_handle(const uint8_t *in, size_t len, uint8_t *out, size_t cap);

static double now(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec + t.tv_nsec / 1e9;
}

static int cmp(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return (x > y) - (x < y);
}

int main(void) {
  size_t cap_in = 4096, count = 0, maxlen = 0, total = 0;
  uint8_t **in = malloc(cap_in * sizeof *in);
  size_t *len = malloc(cap_in * sizeof *len);
  char path[4096];
  while (fgets(path, sizeof path, stdin)) {
    path[strcspn(path, "\n")] = 0;
    FILE *f = fopen(path, "rb");
    if (!f) continue;
    fseek(f, 0, SEEK_END);
    long l = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (count == cap_in) {
      cap_in *= 2;
      in = realloc(in, cap_in * sizeof *in);
      len = realloc(len, cap_in * sizeof *len);
    }
    in[count] = malloc(l ? l : 1);
    len[count] = fread(in[count], 1, l, f);
    fclose(f);
    if (len[count] > maxlen) maxlen = len[count];
    total += len[count];
    count++;
  }
  if (!count) return 1;
  size_t cap = maxlen * 8 + 1024;
  uint8_t *out = malloc(cap);
  double ns[5];
  volatile size_t sink = 0;
  for (int r = 0; r < 5; r++) {
    size_t calls = 0;
    double t0 = now(), t1;
    do {
      for (size_t i = 0; i < count; i++) sink += tureen_bridge_handle(in[i], len[i], out, cap);
      calls += count;
      t1 = now();
    } while (t1 - t0 < 1.5);
    ns[r] = (t1 - t0) * 1e9 / calls;
  }
  qsort(ns, 5, sizeof ns[0], cmp);
  printf("{\"inputs\": %zu, \"input_bytes\": %zu, \"ns_per_call_median\": %.1f, \"ns_per_call_min\": %.1f, \"ns_per_call_max\": %.1f}\n",
         count, total, ns[2], ns[0], ns[4]);
  return 0;
}
