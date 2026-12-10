/* Minimal platform layer used by the E1 Windows prototypes (C ABI). */
#ifndef TUREEN_PAL_H
#define TUREEN_PAL_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Returns nonzero to quit after replying "ok". */
typedef int (*tureen_on_message)(const char *utf8);
int tureen_pal_run(const unsigned char *html, size_t len, const char *mode, tureen_on_message cb);
long long tureen_pal_now_ns(void);
#ifdef __cplusplus
}
#endif
#endif
