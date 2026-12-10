// Arbitrary scheme requests (assets, byte-channel calls, stream reads).
// Input: method byte, then URL, then "\n", then body.
#include <cstdlib>

#include "fuzz_common.h"
#include "../src/pal/android/resource.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  auto &e = fuzz::env();
  if (size < 1) return 0;
  static const char *methods[] = {"GET", "POST", "HEAD", "PUT"};
  std::string method = methods[data[0] & 3];
  std::string_view rest(reinterpret_cast<const char *>(data + 1), size - 1);
  size_t nl = rest.find('\n');
  std::string url = "tureen://app/" + std::string(rest.substr(0, nl));
  if (tureen::android::public_asset(url) && url.rfind("tureen://app/__tureen/", 0) == 0) std::abort();
  std::string body = nl == std::string_view::npos ? std::string() : std::string(rest.substr(nl + 1));
  // Keep a stream open so stream URLs reach real state now and then.
  if (e.rt.stats().streams_alive == 0 && (data[0] & 4)) {
    auto left = std::make_shared<int>(data[0] >> 3);
    e.rt.open_stream(e.wid, [left](std::string &out, size_t, bool &last, const tureen::CancelToken &) {
      out = "abc";
      last = --*left <= 0;
      return true;
    });
    fake::settle([&] { return e.rt.stats().tasks_alive == 0; }, 1000);
  }
  int t = fake::request(e.w, method, url, body, (data[0] & 0x80) == 0);
  fake::settle([&] { return e.rt.stats().tasks_alive == 0; }, 1000);
  for (int i = 0; i < 2; i++) fake::drain_once(0);
  e.settle();
  // Stream reads may stay pending until the idle timeout, which settle() fires.
  for (int i = 0; i < 2; i++) fake::drain_once(0);
  if (!fake::response(t)) std::abort();
  fake::clear_results();
  return 0;
}
