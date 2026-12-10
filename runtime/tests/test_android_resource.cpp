#include "check.h"
#include "../src/pal/android/resource.h"

TEST(android_asset_routing) {
  using tureen::android::public_asset;
  CHECK(public_asset("tureen://app/index.html?v=3"));
  CHECK(!public_asset("tureen://app.evil/index.html"));
  CHECK(!public_asset("tureen://app/%2e%2e/private"));
  CHECK(!public_asset("tureen://app/__tureen/call?id=2"));
  CHECK(!public_asset("tureen://app/%5f_tureen/stream/1"));
}

TEST_MAIN
