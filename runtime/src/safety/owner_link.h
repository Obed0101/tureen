// A link from background threads back to an owner that lives on the main
// thread (C++ safety profile, Layer 2). Header-only and internal.
//
// A detached thread must not keep a raw pointer to an object it does not own:
// the owner can be destroyed while the thread still runs. Instead the owner
// creates a shared OwnerLink<T> and gives the thread a copy of the
// shared_ptr. The owner calls sever() before it is destroyed. From then on
// with() does not run its function, so a late completion is a no-op.
//
// The pointer to the owner sits behind a Mutex. with() holds the Mutex while
// its function runs, so sever() waits for a running with() to finish. The
// function passed to with() must not destroy the owner or sever the link:
// that traps instead of deadlocking.
#pragma once
#include <atomic>
#include <memory>
#include <thread>
#include <utility>

#include "safety/checked.h"
#include "safety/sync.h"

namespace tureen::safety {

template <class T>
class OwnerLink {
 public:
  explicit OwnerLink(T &owner) noexcept : owner_(&owner) {}
  OwnerLink(const OwnerLink &) = delete;
  OwnerLink &operator=(const OwnerLink &) = delete;

  // Called by the owner before it is destroyed. When it returns, no with()
  // is running and none will reach the owner again.
  void sever() TUREEN_EXCLUDES(mu_) {
    if (runner_.load() == std::this_thread::get_id()) trap();
    MutexLock lock(mu_);
    owner_ = nullptr;
  }

  // Any thread. A hint only: the owner can go away right after it returns.
  bool alive() const TUREEN_EXCLUDES(mu_) {
    MutexLock lock(mu_);
    return owner_ != nullptr;
  }

  // Runs f(owner) with the link locked if the owner is still alive. Returns
  // whether f ran.
  template <class F>
  bool with(F &&f) TUREEN_EXCLUDES(mu_) {
    MutexLock lock(mu_);
    if (!owner_) return false;
    struct Running {
      std::atomic<std::thread::id> &id;
      explicit Running(std::atomic<std::thread::id> &r) : id(r) { id.store(std::this_thread::get_id()); }
      ~Running() { id.store(std::thread::id()); }
    } running(runner_);
    std::forward<F>(f)(*owner_);
    return true;
  }

 private:
  mutable Mutex mu_;
  T *owner_ TUREEN_GUARDED_BY(mu_);
  // The thread inside with(), to catch a re-entrant sever().
  std::atomic<std::thread::id> runner_{std::thread::id()};
};

// Posts f to run later through post (for example Runtime::post_main). When it
// runs, f(owner) is called only if the link is still alive. Returns false,
// without posting, if the owner is already gone or post refused the work.
template <class T, class Post, class F>
bool post_to_owner(const std::shared_ptr<OwnerLink<T>> &link, Post &&post, F f) {
  if (!link || !link->alive()) return false;
  return std::forward<Post>(post)([link, f = std::move(f)]() mutable { link->with(f); });
}

}  // namespace tureen::safety
