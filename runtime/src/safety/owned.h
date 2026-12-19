// Owner and borrow wrappers (C++ safety profile, Layer 2). Header-only and
// internal.
//
// Owned<T, D> is a std::unique_ptr with a stated deleter (for example a GLib
// or COM release function). Borrow<T> is a non-owning reference that cannot
// be null by construction.
//
// With TUREEN_BORROW_CHECKS (on in debug and sanitizer builds), an Owned
// carries a token and each Borrow made from it holds a weak copy. Using the
// Borrow after its Owned released or destroyed the object traps. Without it,
// Borrow is a plain pointer. Set TUREEN_BORROW_CHECKS to 0 or 1 before the
// first include only in a program whose every translation unit sets it the
// same way. The cost of the checks is UNVERIFIED until measured.
#pragma once
#include <memory>
#include <utility>

#include "safety/checked.h"

#ifndef TUREEN_BORROW_CHECKS
#if !defined(NDEBUG) || defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define TUREEN_BORROW_CHECKS 1
#endif
#endif
#ifndef TUREEN_BORROW_CHECKS
#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define TUREEN_BORROW_CHECKS 1
#endif
#endif
#endif
#ifndef TUREEN_BORROW_CHECKS
#define TUREEN_BORROW_CHECKS 0
#endif

namespace tureen::safety {

template <class T, class D = std::default_delete<T>>
class Owned;

template <class T>
class Borrow {
 public:
  // From a reference, so it is never null. Not tracked: it cannot tell when
  // the referenced object dies.
  explicit Borrow(T &ref) noexcept : ptr_(&ref) {}

  // False once the owner released or destroyed the object (checked builds
  // only; always true otherwise).
  bool alive() const noexcept {
#if TUREEN_BORROW_CHECKS
    return !tracked_ || !token_.expired();
#else
    return true;
#endif
  }

  T *get() const {
    if (!alive()) trap();
    return ptr_;
  }
  T *operator->() const { return get(); }
  T &operator*() const { return *get(); }

 private:
  template <class U, class D>
  friend class Owned;
  T *ptr_;
#if TUREEN_BORROW_CHECKS
  Borrow(T &ref, const std::shared_ptr<char> &token) noexcept
      : ptr_(&ref), token_(token), tracked_(true) {}
  std::weak_ptr<char> token_;
  bool tracked_ = false;
#endif
};

template <class T, class D>
class Owned {
 public:
  Owned() = default;
  explicit Owned(T *p, D deleter = D()) : ptr_(p, std::move(deleter)) { arm(); }
  Owned(Owned &&) = default;
  Owned &operator=(Owned &&) = default;
  Owned(const Owned &) = delete;
  Owned &operator=(const Owned &) = delete;

  T *get() const noexcept { return ptr_.get(); }
  T &operator*() const { return *ptr_; }
  T *operator->() const noexcept { return ptr_.get(); }
  explicit operator bool() const noexcept { return static_cast<bool>(ptr_); }

  // Destroys the current object, if any, and takes p. Old borrows expire.
  void reset(T *p = nullptr) {
    ptr_.reset(p);
    arm();
  }

  // Gives up ownership without destroying the object. Borrows expire.
  T *release() noexcept {
#if TUREEN_BORROW_CHECKS
    token_.reset();
#endif
    return ptr_.release();
  }

  // A borrow of the owned object. Traps if this Owned is empty.
  Borrow<T> borrow() const {
    if (!ptr_) trap();
#if TUREEN_BORROW_CHECKS
    return Borrow<T>(*ptr_, token_);
#else
    return Borrow<T>(*ptr_);
#endif
  }

 private:
  void arm() {
#if TUREEN_BORROW_CHECKS
    token_ = ptr_ ? std::make_shared<char>('\0') : nullptr;
#endif
  }

  std::unique_ptr<T, D> ptr_;
#if TUREEN_BORROW_CHECKS
  std::shared_ptr<char> token_;
#endif
};

}  // namespace tureen::safety
