// E1 Windows, C++ core over the C shim (pal_win.c). Mirrors ../cpp/main.cpp.
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include "tureen_pal.h"
#include "index_html.h"

namespace {
bool ram_mode = false;

int on_message(const char *s) {
  std::string_view msg(s);
  if (msg == "ready") {
    std::printf("READY %lld\n", tureen_pal_now_ns());
  } else if (msg.substr(0, 7) == "result:") {
    std::string body(msg.substr(7));
    std::printf("RESULT %s\n", body.c_str());
  } else if (msg == "done") {
    return !ram_mode;
  }
  std::fflush(stdout);
  return 0;
}
} // namespace

int main() {
  const char *env = std::getenv("TUREEN_BENCH");
  std::string mode = env ? env : "startup";
  ram_mode = mode == "ram";
  return tureen_pal_run(index_html, index_html_len, mode.c_str(), on_message);
}
