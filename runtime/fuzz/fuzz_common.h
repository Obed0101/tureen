// A runtime on the fake PAL shared by the stateful fuzzers.
#pragma once
#include "fake_pal.h"
#include "runtime.h"

namespace fuzz {

struct Env {
  tureen::Runtime rt;
  tureen_window *w = nullptr;
  uint64_t wid = 0;
  std::vector<tureen::Responder> parked;
  Env() {
    using namespace tureen;
    rt.register_op("t.echo", {}, [](Request &r) { r.responder.respond(Result::ok(r.args)); });
    rt.register_op("t.bytes", {}, [](Request &r) { r.responder.respond(Result::binary(std::string(r.body))); });
    rt.register_op("t.park", {}, [this](Request &r) {
      if (parked.size() < 64) parked.push_back(r.responder);
    });
    rt.set_assets([](std::string_view p) -> std::optional<AssetFile> {
      if (p == "/index.html") return AssetFile{"x", {}};
      return std::nullopt;
    });
    rt.on_last_window_closed([] {});
    rt.init();
    wid = *rt.open_window({});
    w = fake::window(0);
  }
  // Ends every pending call and stream so nothing accumulates.
  void settle() {
    for (auto &p : parked) p.respond(tureen::Result::ok());
    parked.clear();
    fake::advance(3600000);
    while (fake::timers_pending()) fake::advance(3600000);
    if (rt.stats().calls_alive != 0) std::abort();
  }
};

inline Env &env() {
  static Env *e = new Env();  // never destroyed: the fuzzer exits without cleanup
  return *e;
}

}  // namespace fuzz
