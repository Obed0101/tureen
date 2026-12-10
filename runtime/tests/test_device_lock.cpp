#include "check.h"
#include "../../cli/src/device_lock.h"

TEST(exclusive_expiring_lease) {
  using namespace std::chrono;
  tureen::cli::DeviceLock lock;
  auto t = decltype(lock)::Clock::time_point{};
  CHECK(lock.claim("a", "first", false, t));
  CHECK(!lock.claim("b", "second", true, t + seconds(30)));
  CHECK(lock.claim("a", "first", false, t + seconds(59)));
  CHECK(!lock.claim("b", "second", false, t + seconds(118)));
  CHECK_EQ(lock.label, "first");
  CHECK(lock.claim("b", "second", false, t + seconds(119)));
  CHECK(lock.claim("b", "second", true, t + seconds(120)));
  CHECK(lock.claim("a", "first", false, t + seconds(120)));
}
TEST_MAIN
