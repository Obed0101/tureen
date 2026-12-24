// TSan positive control only, never linked into a runtime or test application.
#include <mutex>

int main() {
  std::mutex a, b;
  {
    std::lock_guard<std::mutex> first(a);
    std::lock_guard<std::mutex> second(b);
  }
  // One thread, no actual deadlock: both mutexes have been released.
  std::lock_guard<std::mutex> first(b);
  std::lock_guard<std::mutex> second(a);
}
