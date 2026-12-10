// Exercise both JSON and the delta decoder (including malformed VLQs).
#include "../../cli/src/source_map.h"
extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  using namespace tureen;
  std::string raw(reinterpret_cast<const char *>(data), size);
  (void)cli::mapped_location(raw, 2, 20);
  auto wrapper = json::Value::object();
  wrapper.set("version", json::Value::number(3));
  wrapper.set("sources", json::Value::array().push(json::Value::string("index.ts")));
  wrapper.set("mappings", json::Value::string(raw));
  (void)cli::mapped_location(json::write(wrapper), 3, 50);
  return 0;
}
