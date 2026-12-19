// Window registry of the GTK PAL (C++ safety profile, stage 2). It has no
// GTK dependency, so the unit tests build it without a display.
//
// The registry owns every window. GLib and WebKit callbacks get the window's
// Handle as their user_data (Handle::to_context) and look it up with
// from_context(). Once a window is destroyed, its handle is stale and the
// lookup returns nullptr, so a late callback does nothing.
//
// The public C ABI (include/tureen/pal.h) hands raw tureen_window pointers
// back to the PAL. find() looks such a pointer up without dereferencing it.
// It cannot tell a destroyed window from a new one that reuses the address;
// that limit belongs to the ABI.
//
// Not thread safe: use it only on the GTK main thread.
#pragma once
#include <cstddef>
#include <memory>
#include <unordered_map>
#include <utility>

#include "../../safety/handle.h"

namespace tureen::gtk {

template <class W>
class WindowRegistry {
 public:
  using Id = tureen::safety::Handle<W>;

  WindowRegistry() = default;
  ~WindowRegistry() {
    // A view can call back while dropping its last reference. Keep both
    // lookup structures alive until every window has been invalidated.
    while (!live_.empty()) destroy(live_.begin()->second);
  }
  WindowRegistry(const WindowRegistry &) = delete;
  WindowRegistry &operator=(const WindowRegistry &) = delete;

  // Takes ownership. Returns an invalid id for a null window or a full table;
  // the window is then destroyed.
  Id adopt(std::unique_ptr<W> w) {
    const W *raw = w.get();
    Id id = table_.insert(std::move(w));
    if (id.valid()) live_.emplace(raw, id);
    return id;
  }

  // The window, or nullptr if the id is invalid or stale.
  W *get(Id id) const noexcept { return table_.resolve(id); }

  // For callbacks: ctx is the value of Id::to_context().
  W *from_context(void *ctx) const noexcept { return get(Id::from_context(ctx)); }

  // For pointers that come through the C ABI. Never dereferences w.
  W *find(const W *w) const {
    if (w == nullptr) return nullptr;
    auto it = live_.find(w);
    return it == live_.end() ? nullptr : table_.resolve(it->second);
  }

  // Destroys the window. The id and the pointer are stale before its
  // destructor runs. Returns false if the id is already stale.
  bool destroy(Id id) {
    W *w = table_.resolve(id);
    if (w == nullptr) return false;
    live_.erase(w);
    return table_.destroy(id);
  }

  std::size_t size() const noexcept { return table_.size(); }

 private:
  tureen::safety::HandleTable<W> table_;
  std::unordered_map<const W *, Id> live_;
};

}  // namespace tureen::gtk
