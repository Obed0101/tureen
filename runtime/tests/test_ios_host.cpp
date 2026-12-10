#include "check.h"
#include "fake_pal.h"
#include "host.h"

using namespace tureen;
namespace {
constexpr char manifest[] = R"({"app":{"id":"dev.tureen.test","name":"Test","version":"1.0.0"}})";
constexpr char origin[] = "http://127.0.0.1:5173";
}
TEST(release_serves_bundle_but_never_trusts_dev_server) {
  fake::reset();
  Runtime rt;
  CHECK(ios::launch<false>(rt, manifest, [](std::string_view path) -> std::optional<AssetFile> {
    if (path == "/index.html") return AssetFile{"hello", "text/html"};
    return std::nullopt;
  }, origin));
  auto *w = fake::window();
  CHECK(!fake::navigate_allowed(w, "http://127.0.0.1:5173/"));
  auto response = fake::response(fake::request(w, "GET", "tureen://app/"));
  CHECK(response && response->status == 200 && response->body == "hello");
}
TEST(dev_admits_only_the_configured_origin) {
  fake::reset();
  Runtime rt;
  CHECK(!ios::launch<true>(rt, manifest, {}, "http://192.0.2.1:5173"));
  CHECK(ios::launch<true>(rt, manifest, {}, origin));
  CHECK(fake::navigate_allowed(fake::window(), "http://127.0.0.1:5173/"));
  CHECK(!fake::navigate_allowed(fake::window(), "http://127.0.0.1:5174/"));
}
TEST_MAIN
