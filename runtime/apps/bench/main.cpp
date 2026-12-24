// bench: IPC workloads of specs/BENCHMARK_METHODOLOGY.md#ipc.
// The main window drives the run; with TUREEN_SELFTEST=1 it opens four extra
// windows for the event fan-out case and reports one SELFTEST line.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "app.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#elif defined(__APPLE__)
#include <mach/mach.h>
#endif

using namespace tureen;

// Monotonic native clock in microseconds. Pages map it to their own
// timeline with bench.clock (see clock offset in web/clock.js).
static int64_t mono_us() {
  return std::chrono::duration_cast<std::chrono::microseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// Resident set of the app process (not the WebView processes): VmRSS on
// Linux, the working set on Windows, the resident size on macOS.
static int64_t rss_kib() {
#if defined(_WIN32)
  PROCESS_MEMORY_COUNTERS pmc{};
  if (K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc))
    return static_cast<int64_t>(pmc.WorkingSetSize / 1024);
  return -1;
#elif defined(__APPLE__)
  mach_task_basic_info_data_t info{};
  mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
  if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS)
    return static_cast<int64_t>(info.resident_size / 1024);
  return -1;
#else
  std::ifstream f("/proc/self/status");
  std::string line;
  while (std::getline(f, line))
    if (line.rfind("VmRSS:", 0) == 0) return std::stoll(line.substr(6));
  return -1;  // not available on this platform
#endif
}

int main() {
  Runtime rt;
  static std::atomic<int64_t> cancel_seen_us{0};
  static int64_t cancel_mark_us = 0;
  rt.register_op("bench.nop", {}, [](Request &r) { r.responder.respond(Result::ok()); });
  rt.register_op("bench.echo", {}, [](Request &r) { r.responder.respond(Result::ok(r.args)); });
  rt.register_op("bench.sink", {}, [](Request &r) {
    r.responder.respond(Result::ok(json::Value::number(static_cast<int64_t>(r.body.size()))));
  });
  rt.register_op("bench.rss", {}, [](Request &r) { r.responder.respond(Result::ok(json::Value::number(rss_kib()))); });
  rt.register_op("bench.stream", {}, [&rt](Request &r) {
    const json::Value *b = r.args.get("bytes");
    uint64_t total = b && b->as_int() && *b->as_int() > 0 ? static_cast<uint64_t>(*b->as_int()) : 0;
    auto pos = std::make_shared<uint64_t>(0);
    auto id = rt.open_stream(r.window_id, [pos, total](std::string &out, size_t max, bool &last, const CancelToken &) {
      size_t n = static_cast<size_t>(std::min<uint64_t>(max, total - *pos));
      out.assign(n, 'x');
      *pos += n;
      last = *pos == total;
      return true;
    });
    if (!id) {
      r.responder.respond(Result::error(code::kLimit, "too many streams"));
      return;
    }
    r.responder.respond(Result::ok(json::Value::number(static_cast<int64_t>(*id))));
  });
  OpOptions blocking;
  blocking.blocking = true;
  rt.register_op("bench.spin", blocking, [](Request &r) {
    while (!r.cancel.cancelled()) std::this_thread::sleep_for(std::chrono::microseconds(50));
    cancel_seen_us = mono_us();
  });
  rt.register_op("bench.clock", {}, [](Request &r) { r.responder.respond(Result::ok(json::Value::number(mono_us()))); });
  // The page sends bench.cancelMark right before abort(); messages arrive in
  // order, so mark → handler stop is the native share of cancellation.
  rt.register_op("bench.cancelMark", {}, [](Request &r) {
    cancel_mark_us = mono_us();
    r.responder.respond(Result::ok());
  });
  rt.register_op("bench.cancelSeen", {}, [](Request &r) {
    int64_t seen = cancel_seen_us.exchange(0);
    r.responder.respond(Result::ok(json::Value::number(seen ? seen - cancel_mark_us : 0)));
  });
  // Fan-out: one event per millisecond to every window, each carrying the
  // native monotonic time in microseconds. Event k is due k ms after the
  // start; each timer tick sends every event that is due, so the rate stays
  // 1000/s when the PAL timer is coarser than 1 ms (about 15.6 ms with
  // SetTimer on Windows, a few ms with NSTimer on macOS) and events then go
  // out in bursts.
  struct Fanout {
    Runtime *rt;
    int64_t count;
    int64_t seq;
    int64_t start_us;
  };
  rt.register_op("bench.fanout", {}, [&rt](Request &r) {
    const json::Value *n = r.args.get("count");
    auto f = std::make_unique<Fanout>(Fanout{&rt, n && n->as_int() ? *n->as_int() : 0, 0, mono_us()});
    struct Tick {
      static void schedule(std::unique_ptr<Fanout> next) {
        // A one-shot main-thread timer takes ownership only on success.
        auto *pending = next.release();
        if (!tureen_pal_timer_start(1, &Tick::fire, pending)) next.reset(pending);
      }
      static void fire(void *p) {
        std::unique_ptr<Fanout> f(static_cast<Fanout *>(p));
        int64_t due = std::min(f->count, (mono_us() - f->start_us) / 1000);
        while (f->seq < due) {
          json::Value v = json::Value::object();
          v.set("seq", json::Value::number(f->seq++));
          v.set("us", json::Value::number(mono_us()));
          f->rt->emit(0, "fan", v, true);
        }
        if (f->seq < f->count) schedule(std::move(f));
      }
    };
    if (f->count > 0) {
      Tick::schedule(std::move(f));
    } else {
      rt.emit(0, "fanDone", json::Value(), true);  // count 0: receivers report
    }
    r.responder.respond(Result::ok());
  });
  // Each receiver acknowledges every event at once; the native side measures
  // event → acknowledgement on its own clock, free of timer coarsening.
  static std::map<uint64_t, std::vector<int64_t>> acks;
  rt.register_op("bench.fanAck", {}, [](Request &r) {
    const json::Value *us = r.args.get("us");
    if (us && us->as_int()) acks[r.window_id].push_back(mono_us() - *us->as_int());
    r.responder.respond(Result::ok());
  });
  rt.register_op("bench.fanAcks", {}, [](Request &r) {
    json::Value all = json::Value::array();
    for (auto &kv : acks) {
      json::Value w = json::Value::array();
      for (int64_t v : kv.second) w.push(json::Value::number(v));
      all.push(std::move(w));
    }
    r.responder.respond(Result::ok(std::move(all)));
  });
  // Pages of the extra windows report what they received here.
  static std::string fan_reports = "[";
  static int fan_count = 0;
  rt.register_op("bench.fanReport", {}, [](Request &r) {
    if (fan_count++) fan_reports += ",";
    fan_reports += json::write(r.args);
    r.responder.respond(Result::ok());
  });
  rt.register_op("bench.fanReports", {}, [](Request &r) {
    auto parsed = json::parse(fan_reports + "]");
    r.responder.respond(Result::ok(parsed.ok() ? parsed.value : json::Value::array()));
  });
  rt.register_op("bench.openWindows", {}, [&rt](Request &r) {
    const json::Value *n = r.args.get("count");
    int64_t count = n && n->as_int() ? *n->as_int() : 0;
    for (int64_t i = 0; i < count && i < 8; i++) {
      WindowOptions o;
      o.title = "fan-out " + std::to_string(i + 1);
      o.width = 320;
      o.height = 240;
      o.url = "tureen://app/fan.html";
      rt.open_window(o);
    }
    r.responder.respond(Result::ok());
  });
  WindowOptions opts;
  opts.title = "Tureen IPC bench";
  return app::run(rt, opts, 900000);
}
