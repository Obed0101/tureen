// stream: native → page streams with credit-based backpressure.
// Op stream.open {bytes, delayMs?} returns {id}; the page reads it with
// __tureen.stream(id). Byte i of a stream is (i*31+7) & 255.
#include <chrono>
#include <thread>

#include "app.h"

using namespace tureen;

int main() {
  Runtime rt;
  rt.register_op("stream.open", {}, [&rt](Request &r) {
    const json::Value *b = r.args.get("bytes");
    const json::Value *d = r.args.get("delayMs");
    int64_t bytes = b && b->as_int() ? *b->as_int() : -1;
    int64_t delay = d && d->as_int() ? *d->as_int() : 0;
    if (bytes < 0 || bytes > (int64_t{1} << 32) || delay < 0 || delay > 1000) {
      r.responder.respond(Result::error(code::kInvalidArgument, "bytes in [0, 4 GiB], delayMs in [0, 1000]"));
      return;
    }
    auto pos = std::make_shared<uint64_t>(0);
    uint64_t total = static_cast<uint64_t>(bytes);
    auto id = rt.open_stream(
        r.window_id,
        [pos, total, delay](std::string &out, size_t max, bool &last, const CancelToken &c) {
          if (delay) std::this_thread::sleep_for(std::chrono::milliseconds(delay));
          if (c.cancelled()) return false;
          size_t n = static_cast<size_t>(std::min<uint64_t>(max, total - *pos));
          out.resize(n);
          for (size_t i = 0; i < n; i++) out[i] = static_cast<char>(((*pos + i) * 31 + 7) & 255);
          *pos += n;
          last = *pos == total;
          return true;
        },
        "application/octet-stream");
    if (!id) {
      r.responder.respond(Result::error(code::kLimit, "too many open streams"));
      return;
    }
    json::Value v = json::Value::object();
    v.set("id", json::Value::number(static_cast<int64_t>(*id)));
    r.responder.respond(Result::ok(v));
  });
  rt.register_op("stream.stats", {}, [&rt](Request &r) {
    Stats s = rt.stats();
    json::Value v = json::Value::object();
    v.set("open", json::Value::number(static_cast<int64_t>(s.streams_alive)));
    v.set("opened", json::Value::number(static_cast<int64_t>(s.streams_opened)));
    v.set("closed", json::Value::number(static_cast<int64_t>(s.streams_closed)));
    v.set("creditViolations", json::Value::number(static_cast<int64_t>(s.credit_violations)));
    r.responder.respond(Result::ok(v));
  });
  WindowOptions opts;
  opts.title = "Tureen streams";
  return app::run(rt, opts, 300000);
}
