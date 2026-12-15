// Reference C++ sidecar using sdk/cpp/tureen_sidecar.hpp.
// Build (Linux x64): see ../../build.sh at the example root.
#include <algorithm>
#include <string>
#include <vector>

#include "tureen_sidecar.hpp"

using namespace tureen::sidecar_sdk;

int main() {
  Sidecar sidecar("hello", "1.0.0", {"hello.greet", "hello.repeat", "hello.reverse", "hello.upload"});
  sidecar.input_port("hello.upload", "data");
  return sidecar.run([](Call &call) {
    if (call.op == "hello.greet") {
      const Json *name = call.args.get("name");
      std::string who = name && name->is_string() ? name->text() : "";
      Json result = Json::object();
      result.set("message", Json::string("Hello, " + who + "!"));
      call.ok(std::move(result));
      return;
    }
    if (call.op == "hello.repeat") {
      const Json *text = call.args.get("text");
      const Json *chunks = call.args.get("chunks");
      std::string value = text && text->is_string() ? text->text() : "";
      int64_t count = chunks && chunks->is_number() ? chunks->as_int(1) : 1;
      if (count < 1) count = 1;
      Json result = Json::object();
      result.set("count", Json::number(count));
      StreamInfo *stream = call.output("data");
      if (!stream) {
        call.fail("E_INTERNAL", "missing data stream");
        return;
      }
      int64_t index = 0;
      call.produce("data", [&call, value, count, index](std::string &chunk, bool &last) mutable {
        if (index >= count) return false;
        chunk = value;
        last = index + 1 >= count;
        Json progress = Json::object();
        progress.set("n", Json::number(index + 1));
        call.emit("hello.progress", progress);
        index++;
        return true;
      });
      call.ok(std::move(result));
      return;
    }
    if (call.op == "hello.reverse") {
      std::string reversed(call.body.rbegin(), call.body.rend());
      call.bytes(std::move(reversed));
      return;
    }
    if (call.op == "hello.upload") {
      call.defer();
      int64_t partial = -1;
      if (const Json *p = call.args.get("partialBytes"); p && p->is_number()) partial = p->as_int(-1);
      struct UploadState {
        int64_t bytes = 0;
        int64_t chunks = 0;
        uint32_t checksum = 0;
        bool closed = false;
      };
      auto state = std::make_shared<UploadState>();
      call.on_input("data", [&call, state, partial](std::string_view chunk, bool last) {
        if (state->closed) return;
        if (chunk.size() > (1u << 20)) {
          call.fail("E_LIMIT", "input chunk too large");
          return;
        }
        state->bytes += static_cast<int64_t>(chunk.size());
        state->chunks++;
        for (unsigned char c : chunk) state->checksum = state->checksum * 31u + c;
        Json result = Json::object();
        result.set("bytes", Json::number(state->bytes));
        result.set("chunks", Json::number(state->chunks));
        result.set("checksum", Json::number(static_cast<int64_t>(state->checksum)));
        if (partial > 0 && state->bytes >= partial && !last) {
          state->closed = true;
          call.close_input("data", "E_CANCELLED");
          result.set("closedEarly", Json::boolean(true));
          call.ok(std::move(result));
          return;
        }
        if (last) call.ok(std::move(result));
      });
      call.on_input_close("data", [&call, state](const std::string &code) {
        if (!state->closed && !call.result_sent) call.fail(code, "input stream closed");
      });
      return;
    }
    call.fail("E_UNSUPPORTED", "unknown operation " + call.op);
  });
}
