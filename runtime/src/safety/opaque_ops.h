// UI-thread ownership behind typed, opaque C ABI tokens. A token is never
// dereferenced, even to find the window that owns the operation.
#pragma once

#include <memory>
#include <utility>

#include "handle.h"

namespace tureen::safety {
template <class T>
class OpaqueOps {
  using Owner = std::unique_ptr<T>;
  using Id = Handle<Owner>;
  HandleTable<Owner> slots_;

 public:
  T *start(Owner op) {
    if (!op) return nullptr;
    auto id = slots_.insert(std::make_unique<Owner>(std::move(op)));
    return static_cast<T *>(id.to_context());
  }

  T *get(T *token) const {
    auto *slot = slots_.resolve(Id::from_context(token));
    return slot ? slot->get() : nullptr;
  }

  Owner take(T *token) {
    auto id = Id::from_context(token);
    auto *slot = slots_.resolve(id);
    if (!slot) return {};
    auto op = std::move(*slot);
    slots_.destroy(id);
    return op;
  }
};
}  // namespace tureen::safety
