// Reference test sidecar built on sdk/cpp/tureen_sidecar.hpp. Used to test
// cancellation response and call/tombstone cleanup in the helper.
#include <string>

#include "tureen_sidecar.hpp"

using namespace tureen::sidecar_sdk;

int main() {
  Sidecar sidecar("helper", "1.0.0", {"helper.body", "helper.deferFail", "helper.deferOk", "helper.ping"});
  return sidecar.run([](Call &call) {
    if (call.op == "helper.ping") {
      const Json *text = call.args.get("text");
      Json result = Json::object();
      result.set("text", Json::string(text && text->is_string() ? text->text() : ""));
      call.ok(std::move(result));
      return;
    }
    if (call.op == "helper.body") {
      Json result = Json::object();
      result.set("len", Json::number(static_cast<int64_t>(call.body.size())));
      call.ok(std::move(result));
      return;
    }
    if (call.op == "helper.deferOk") {
      call.defer();
      Json result = Json::object();
      result.set("text", Json::string("deferred"));
      call.ok(std::move(result));
      return;
    }
    if (call.op == "helper.deferFail") {
      call.defer();
      call.fail("E_BUSY", "deferred failure");
      return;
    }
    call.fail("E_UNSUPPORTED", "unknown operation " + call.op);
  });
}
