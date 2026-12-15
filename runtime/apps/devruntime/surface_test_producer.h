// Dev-runtime-only test producer (ADR 0017): fills every visible surface
// with an animated CPU test pattern so presentation validation does not need
// an application frame source. Never linked into release runtimes. No app
// operation or page JavaScript can supply frames in this slice.
#pragma once

#include <cstdint>
#include <map>
#include <string>

#include "tureen/pal.h"

namespace tureen {
class Runtime;
}

namespace tureen::dev {

class SurfaceTestProducer {
 public:
  void start(Runtime &rt);
  void stop();

 private:
  static void on_timer(void *arg);
  void tick();

  Runtime *rt_ = nullptr;
  uint64_t timer_ = 0;
  bool running_ = false;
  uint64_t tick_count_ = 0;
  std::map<std::pair<uint64_t, std::string>, uint64_t> sequences_;
};

}  // namespace tureen::dev
