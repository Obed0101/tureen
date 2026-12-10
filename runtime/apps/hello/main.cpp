// hello: the smallest Tureen app. Calls, bytes, cancellation, events.
#include <atomic>
#include <chrono>
#include <thread>

#include "app.h"

using namespace tureen;

int main() {
  Runtime rt;
  static std::atomic<int> cancelled_seen{0};
  rt.register_op("hello.greet", {}, [](Request &r) {
    const json::Value *name = r.args.get("name");
    if (!name || !name->is_string() || name->text().size() > 100) {
      r.responder.respond(Result::error(code::kInvalidArgument, "name must be a string of up to 100 bytes"));
      return;
    }
    json::Value v = json::Value::object();
    v.set("message", json::Value::string("Hello, " + name->text() + "!"));
    r.responder.respond(Result::ok(v));
  });
  rt.register_op("hello.reverse", {}, [](Request &r) {
    r.responder.respond(Result::binary(std::string(r.body.rbegin(), r.body.rend())));
  });
  OpOptions blocking;
  blocking.blocking = true;
  rt.register_op("hello.sleep", blocking, [](Request &r) {
    const json::Value *ms = r.args.get("ms");
    int64_t total = ms && ms->as_int() ? *ms->as_int() : 0;
    for (int64_t t = 0; t < total; t += 5) {
      if (r.cancel.cancelled()) {
        cancelled_seen++;
        return;  // no reply needed: the runtime already answered
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    r.responder.respond(Result::ok(json::Value::number(total)));
  });
  rt.register_op("hello.cancelled", {}, [](Request &r) {
    r.responder.respond(Result::ok(json::Value::number(cancelled_seen.load())));
  });
  rt.on_event("ping", [&rt](uint64_t window, const json::Value &payload) { rt.emit(window, "pong", payload, true); });
  WindowOptions opts;
  opts.title = "Hello Tureen";
  return app::run(rt, opts);
}
