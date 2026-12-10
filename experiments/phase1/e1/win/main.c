/* E1 Windows, candidate A: C core over the C shim. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tureen_pal.h"
#include "index_html.h"

static int ram_mode;

static int on_message(const char *s) {
  if (strcmp(s, "ready") == 0) { printf("READY %lld\n", tureen_pal_now_ns()); fflush(stdout); }
  else if (strncmp(s, "result:", 7) == 0) { printf("RESULT %s\n", s + 7); fflush(stdout); }
  else if (strcmp(s, "done") == 0) return !ram_mode;
  return 0;
}

int main(void) {
  const char *mode = getenv("TUREEN_BENCH");
  if (!mode) mode = "startup";
  ram_mode = strcmp(mode, "ram") == 0;
  return tureen_pal_run(index_html, index_html_len, mode, on_message);
}
