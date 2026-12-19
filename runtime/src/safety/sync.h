// Annotated synchronization (C++ safety profile, Layer 2). Header-only and
// internal. With Clang and -Wthread-safety, the compiler checks that data
// marked TUREEN_GUARDED_BY is touched only with its mutex held, and that code
// marked TUREEN_REQUIRES(main_thread) is reached only after
// main_thread.assert_held(). Other compilers ignore the annotations.
// std::mutex is wrapped because the standard library annotations are
// UNVERIFIED.
//
// The analysis covers mutex-guarded data only. It does not see atomics,
// lock-free code or pointers that escape a thread.
#pragma once
#include <atomic>
#include <mutex>
#include <thread>
#include <type_traits>
#include <utility>

#include "safety/annotations.h"
#include "safety/checked.h"

namespace tureen::safety {

class TUREEN_CAPABILITY("mutex") Mutex {
 public:
  Mutex() = default;
  Mutex(const Mutex &) = delete;
  Mutex &operator=(const Mutex &) = delete;

  void lock() TUREEN_ACQUIRE() { mu_.lock(); }
  void unlock() TUREEN_RELEASE() { mu_.unlock(); }
  bool try_lock() TUREEN_TRY_ACQUIRE(true) { return mu_.try_lock(); }

 private:
  std::mutex mu_;
};

// Holds a Mutex for its scope.
class TUREEN_SCOPED_CAPABILITY MutexLock {
 public:
  explicit MutexLock(Mutex &mu) TUREEN_ACQUIRE(mu) : mu_(mu) { mu_.lock(); }
  ~MutexLock() TUREEN_RELEASE() { mu_.unlock(); }
  MutexLock(const MutexLock &) = delete;
  MutexLock &operator=(const MutexLock &) = delete;

 private:
  Mutex &mu_;
};

// A value reachable only while its mutex is held: with() locks, calls f with
// a reference to the value and unlocks. The result is returned by value
// (decayed), so a reference into the value cannot escape the lock.
template <class T>
class Guarded {
 public:
  template <class... Args>
  explicit Guarded(Args &&...args) : value_(std::forward<Args>(args)...) {}
  Guarded(const Guarded &) = delete;
  Guarded &operator=(const Guarded &) = delete;

  template <class F>
  auto with(F &&f) -> std::decay_t<std::invoke_result_t<F, T &>> {
    MutexLock lock(mu_);
    return std::forward<F>(f)(value_);
  }
  template <class F>
  auto with(F &&f) const -> std::decay_t<std::invoke_result_t<F, const T &>> {
    MutexLock lock(mu_);
    return std::forward<F>(f)(value_);
  }

 private:
  mutable Mutex mu_;
  T value_ TUREEN_GUARDED_BY(mu_);
};

// A capability for "this code runs on one particular thread" (the main
// thread). bind_current() names the thread once at start-up. assert_held()
// traps on any other thread and tells the analysis the capability is held
// from there on, so functions can say TUREEN_REQUIRES(main_thread). This is
// the compile-time form of the run-time on_main_thread() check.
class TUREEN_CAPABILITY("thread role") ThreadRole {
 public:
  void bind_current() noexcept { owner_.store(std::this_thread::get_id()); }
  bool on_role_thread() const noexcept { return owner_.load() == std::this_thread::get_id(); }
  void assert_held() const TUREEN_ASSERT_CAPABILITY(this) {
    if (!on_role_thread()) trap();
  }

 private:
  std::atomic<std::thread::id> owner_{std::thread::id()};
};

// The main thread of the process.
inline ThreadRole main_thread;

}  // namespace tureen::safety
