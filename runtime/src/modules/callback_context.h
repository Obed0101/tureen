#pragma once

#include <memory>
#include <optional>
#include <utility>

#include "../safety/handle.h"
#include "../safety/sync.h"

namespace tureen::mod::callback {
// C callback contexts. The PAL hands back a void * context. Here that
// context is never the address of an object: it is the number of a
// generation-checked handle (safety/handle.h) into a process-wide table for
// the context's type, which owns the object. A callback whose context is
// stale, unknown or null finds nothing. The PAL calls back on the main
// thread; the tables are locked anyway, so a PAL that broke that rule could
// not corrupt them.
template <class T>
safety::Guarded<safety::HandleTable<T>> &context_table() {
  static safety::Guarded<safety::HandleTable<T>> table;
  return table;
}

// Stores value until a callback takes it. The handle is invalid if the
// table is full.
template <class T>
safety::Handle<T> park(T value) {
  return context_table<T>().with(
      [&](safety::HandleTable<T> &t) { return t.insert(std::make_unique<T>(std::move(value))); });
}

// Takes the value of a context back, at most once.
template <class T>
std::optional<T> unpark(void *ctx) {
  const safety::Handle<T> h = safety::Handle<T>::from_context(ctx);
  // The moved-from shell is destroyed under the lock; the value itself is
  // destroyed by the caller, after the lock is released.
  return context_table<T>().with([&](safety::HandleTable<T> &t) -> std::optional<T> {
    T *p = t.resolve(h);
    if (p == nullptr) return std::nullopt;
    std::optional<T> out(std::move(*p));
    t.destroy(h);
    return out;
  });
}

// A copy of the value of a context, which stays stored.
template <class T>
std::optional<T> peek(void *ctx) {
  const safety::Handle<T> h = safety::Handle<T>::from_context(ctx);
  return context_table<T>().with([&](safety::HandleTable<T> &t) -> std::optional<T> {
    T *p = t.resolve(h);
    if (p == nullptr) return std::nullopt;
    return *p;
  });
}

template <class T>
void forget(safety::Handle<T> h) {
  // Destroys the value, if any, after the table lock is released.
  static_cast<void>(unpark<T>(h.valid() ? h.to_context() : nullptr));
}

}  // namespace tureen::mod::callback
