// Generation-checked handles for C callback contexts (C++ safety profile,
// Layer 2). Header-only and internal.
//
// A C callback carries a Handle<T> as a number (an integer, or a void * that
// is only a number), never a pointer to the object. On entry it calls
// HandleTable::resolve(). If the object was destroyed, its generation no
// longer matches and resolve() returns nullptr, so the callback returns
// without touching freed memory.
//
// HandleTable is not thread safe. Call it from the thread that owns the
// objects (for UI objects, the main thread), or wrap it in Guarded.
#pragma once
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

#include "safety/unsafe.h"

namespace tureen::safety {

// An index and a generation. Generation 0 is never valid, so a
// default-constructed handle resolves to nothing.
template <class T>
struct Handle {
  std::uint32_t index = 0;
  std::uint32_t generation = 0;

  constexpr bool valid() const noexcept { return generation != 0; }
  constexpr std::uint64_t value() const noexcept {
    return (static_cast<std::uint64_t>(generation) << 32) | index;
  }
  static constexpr Handle from_value(std::uint64_t v) noexcept {
    return Handle{static_cast<std::uint32_t>(v), static_cast<std::uint32_t>(v >> 32)};
  }
  constexpr bool operator==(const Handle &o) const noexcept {
    return index == o.index && generation == o.generation;
  }
  constexpr bool operator!=(const Handle &o) const noexcept { return !(*this == o); }

  // The only cast between a handle and a void *. The pointer is a number and
  // is never dereferenced. Needs 64-bit pointers; a 32-bit build fails to
  // compile when this is used.
  void *to_context() const noexcept {
    static_assert(sizeof(void *) >= sizeof(std::uint64_t) || !std::is_same_v<T, T>,
                  "to_context needs 64-bit pointers");
    // SAFETY: the pointer value is only a number that from_context turns back
    // into the same handle; nothing dereferences it.
    TUREEN_UNSAFE_BEGIN("handle value stored in a void * callback slot");
    return reinterpret_cast<void *>(static_cast<std::uintptr_t>(value()));
    TUREEN_UNSAFE_END();
  }
  static Handle from_context(void *ctx) noexcept {
    static_assert(sizeof(void *) >= sizeof(std::uint64_t) || !std::is_same_v<T, T>,
                  "from_context needs 64-bit pointers");
    // SAFETY: ctx is a number produced by to_context; it is never dereferenced.
    TUREEN_UNSAFE_BEGIN("handle value read from a void * callback slot");
    return from_value(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(ctx)));
    TUREEN_UNSAFE_END();
  }
};

// Owns the objects. A slot is reused after destroy() with a new generation,
// so handles to the old object stay stale. The generation wraps after about
// four billion reuses of one slot.
template <class T>
class HandleTable {
 public:
  HandleTable() = default;
  HandleTable(const HandleTable &) = delete;
  HandleTable &operator=(const HandleTable &) = delete;

  // Takes ownership. Returns an invalid handle for a null object or a full table.
  Handle<T> insert(std::unique_ptr<T> object) {
    if (!object) return {};
    std::uint32_t index = 0;
    if (!free_.empty()) {
      index = free_.back();
      free_.pop_back();
    } else {
      if (slots_.size() >= std::numeric_limits<std::uint32_t>::max()) return {};
      index = static_cast<std::uint32_t>(slots_.size());
      slots_.emplace_back();
    }
    Slot &slot = slots_[index];
    slot.object = std::move(object);
    ++live_;
    return Handle<T>{index, slot.generation};
  }

  // The object, or nullptr if the handle is invalid, stale or never issued.
  // Do not keep the pointer past the callback.
  T *resolve(Handle<T> h) const noexcept {
    if (!h.valid() || h.index >= slots_.size()) return nullptr;
    const Slot &slot = slots_[h.index];
    if (slot.generation != h.generation) return nullptr;
    return slot.object.get();
  }

  // Destroys the object. Returns false if the handle is stale. The handle is
  // stale before the destructor runs, so the destructor cannot resolve itself.
  bool destroy(Handle<T> h) {
    if (resolve(h) == nullptr) return false;
    Slot &slot = slots_[h.index];
    std::unique_ptr<T> doomed = std::move(slot.object);
    if (++slot.generation == 0) slot.generation = 1;
    free_.push_back(h.index);
    --live_;
    doomed.reset();
    return true;
  }

  std::size_t size() const noexcept { return live_; }

 private:
  struct Slot {
    std::unique_ptr<T> object;
    std::uint32_t generation = 1;
  };
  std::vector<Slot> slots_;
  std::vector<std::uint32_t> free_;
  std::size_t live_ = 0;
};

}  // namespace tureen::safety
