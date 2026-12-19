// In-flight asynchronous operations of the GTK PAL modules (C++ safety
// profile, stage 2). It has no GTK dependency, so the unit tests build it
// without a display.
//
// A dialog, popup menu, clipboard read or HTTP request lives in an
// AsyncOps table from start until it completes. GLib callbacks get the
// operation's Handle as their user_data (Handle::to_context), never a
// pointer. The callback that completes the operation calls take(): it
// removes the operation from the table and returns its owner, so the
// handle is stale before the completion runs. A second or late callback
// then finds nothing and returns. Whatever is still in the table when the
// table is destroyed is freed with it, so nothing leaks.
//
// Not thread safe: use it only on the GTK main thread.
#pragma once
#include <cstddef>
#include <functional>
#include <memory>
#include <utility>

#include "../../safety/handle.h"
#include "../../safety/sync.h"

namespace tureen::gtk {

template <class Op>
class AsyncOps {
 public:
  using Id = tureen::safety::Handle<Op>;

  AsyncOps() = default;
  AsyncOps(const AsyncOps &) = delete;
  AsyncOps &operator=(const AsyncOps &) = delete;

  // Takes ownership. Returns an invalid id for a null operation or a full
  // table; the operation is then destroyed.
  Id start(std::unique_ptr<Op> op) {
    if (!op) return {};
    auto slot = std::make_unique<Slot>();
    slot->op = std::move(op);
    return to_id(table_.insert(std::move(slot)));
  }

  // The operation, or nullptr if the id is invalid, stale or taken. Do not
  // keep the pointer past the callback.
  Op *get(Id id) const noexcept {
    const Slot *s = table_.resolve(to_slot(id));
    return s ? s->op.get() : nullptr;
  }

  // For callbacks: ctx is the value of Id::to_context().
  Op *from_context(void *ctx) const noexcept { return get(Id::from_context(ctx)); }

  // Removes the operation and hands its owner to the caller, or returns
  // nullptr if the id is invalid, stale or already taken. The id is stale
  // when this returns, so code run by the completion (which may start new
  // operations in this table) cannot reach the operation through it.
  std::unique_ptr<Op> take(Id id) {
    SlotId sid = to_slot(id);
    Slot *s = table_.resolve(sid);
    if (s == nullptr) return nullptr;
    std::unique_ptr<Op> op = std::move(s->op);
    table_.destroy(sid);
    return op;
  }

  std::size_t size() const noexcept { return table_.size(); }

 private:
  struct Slot {
    std::unique_ptr<Op> op;
  };
  using SlotId = tureen::safety::Handle<Slot>;

  static Id to_id(SlotId s) noexcept { return Id{s.index, s.generation}; }
  static SlotId to_slot(Id id) noexcept { return SlotId{id.index, id.generation}; }

  tureen::safety::HandleTable<Slot> table_;
};

// A source can be posted by a worker and destroyed on a different thread.
// Both dispatch and destroy take the same id, without running user code
// (including captured destructors) while holding the table lock.
class SourceCalls {
  using Call = std::function<void()>;
  using Table = AsyncOps<Call>;
  safety::Guarded<Table> calls_;

 public:
  void *add(Call fn) {
    auto call = std::make_unique<Call>(std::move(fn));
    return calls_.with([&](Table &t) { return t.start(std::move(call)); }).to_context();
  }
  std::unique_ptr<Call> take(void *ctx) {
    return calls_.with([&](Table &t) { return t.take(Table::Id::from_context(ctx)); });
  }
};

// A completion callback of the C ABI (include/tureen/pal_modules.h) with the
// caller's context. The context is the caller's opaque value: the PAL never
// dereferences it, it only passes it back as the first argument.
template <class Fn>
struct AbiCallback {
  Fn fn = nullptr;
  void *ctx = nullptr;

  template <class... Args>
  void operator()(Args &&...args) const {
    if (fn) fn(ctx, std::forward<Args>(args)...);
  }
};

}  // namespace tureen::gtk
