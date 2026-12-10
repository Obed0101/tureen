// Arbitrary messages on the message channel: every message gets exactly one
// reply (the fake PAL aborts on double replies), state never leaks.
#include <cstdlib>

#include "fuzz_common.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  auto &e = fuzz::env();
  // Several messages per input, split on newlines, so sequences
  // (call, duplicate id, cancel) are explored.
  std::string_view in(reinterpret_cast<const char *>(data), size);
  std::vector<int> tickets;
  while (!in.empty() && tickets.size() < 16) {
    size_t nl = in.find('\n');
    std::string msg(in.substr(0, nl));
    in = nl == std::string_view::npos ? std::string_view{} : in.substr(nl + 1);
    tickets.push_back(fake::send(e.w, msg));
  }
  e.settle();
  for (int t : tickets)
    if (!fake::reply(t)) std::abort();
  fake::clear_results();
  return 0;
}
