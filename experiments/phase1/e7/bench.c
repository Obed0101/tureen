/* E7 decoder program. Exactly one decoder is compiled in (-DCODEC_GZIP,
 * -DCODEC_BR, -DCODEC_ZSTD or none), so the stripped binary size minus the
 * size of the no-codec build is the cost of that decoder.
 * Usage: bench <manifest> <iterations>   -> JSON on stdout */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(CODEC_GZIP)
#include <zlib.h>
#elif defined(CODEC_BR)
#include <brotli/decode.h>
#elif defined(CODEC_ZSTD)
#include <zstd.h>
#endif

typedef struct { char codec[8]; size_t orig, clen; unsigned char *c; } entry;

static double now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static int decode(const entry *e, unsigned char *out) {
  if (strcmp(e->codec, "raw") == 0) { memcpy(out, e->c, e->clen); return 0; }
#if defined(CODEC_GZIP)
  z_stream s; memset(&s, 0, sizeof s);
  if (inflateInit2(&s, 15 + 16) != Z_OK) return 1;
  s.next_in = e->c; s.avail_in = (uInt)e->clen; s.next_out = out; s.avail_out = (uInt)e->orig;
  int r = inflate(&s, Z_FINISH); inflateEnd(&s);
  return r == Z_STREAM_END && s.total_out == e->orig ? 0 : 2;
#elif defined(CODEC_BR)
  size_t n = e->orig;
  return BrotliDecoderDecompress(e->clen, e->c, &n, out) == BROTLI_DECODER_RESULT_SUCCESS && n == e->orig ? 0 : 3;
#elif defined(CODEC_ZSTD)
  static ZSTD_DCtx *d;
  if (!d) d = ZSTD_createDCtx();
  size_t n = ZSTD_decompressDCtx(d, out, e->orig, e->c, e->clen);
  return !ZSTD_isError(n) && n == e->orig ? 0 : 4;
#else
  return 9;
#endif
}

static int cmp(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return (x > y) - (x < y);
}

int main(int argc, char **argv) {
  if (argc < 3) return 64;
  FILE *m = fopen(argv[1], "r");
  if (!m) return 65;
  int iters = atoi(argv[2]);
  entry *es = NULL; size_t n = 0, cap = 0, maxo = 0;
  char codec[8], path[4096]; size_t orig;
  while (fscanf(m, "%7s %zu %4095s", codec, &orig, path) == 3) {
    if (n == cap) { cap = cap ? cap * 2 : 64; es = realloc(es, cap * sizeof *es); }
    FILE *f = fopen(path, "rb");
    if (!f) return 66;
    fseek(f, 0, SEEK_END); long len = ftell(f); fseek(f, 0, SEEK_SET);
    es[n].c = malloc(len ? len : 1); es[n].clen = fread(es[n].c, 1, len, f); fclose(f);
    strcpy(es[n].codec, codec); es[n].orig = orig;
    if (orig > maxo) maxo = orig;
    n++;
  }
  unsigned char *out = malloc(maxo ? maxo : 1);
  double *t = malloc(sizeof(double) * iters), tmax = 0;
  for (int i = 0; i < iters; i++) {
    double t0 = now_ms();
    for (size_t k = 0; k < n; k++) {
      double a = now_ms();
      if (decode(&es[k], out)) { fprintf(stderr, "decode failed: entry %zu\n", k); return 1; }
      double d = now_ms() - a;
      if (d > tmax && i > 0) tmax = d;
    }
    t[i] = now_ms() - t0;
  }
  qsort(t, iters, sizeof *t, cmp);
  printf("{\"files\": %zu, \"iters\": %d, \"total_ms_median\": %.3f, \"total_ms_p95\": %.3f, \"total_ms_min\": %.3f, \"slowest_file_ms\": %.3f}\n",
         n, iters, t[iters / 2], t[(int)(iters * 0.95)], t[0], tmax);
  return 0;
}
