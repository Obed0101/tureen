// Checked spans and size arithmetic (C++ safety profile, Layer 2).
// Header-only and internal; not part of the public ABI in include/tureen.
//
// The runtime builds as C++17, which has no std::span, so Span is a minimal
// stand-in with the same idea: a pointer and a length that travel together.
// Failures trap (no message) in every build; the try_ variants report them.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <limits>
#include <optional>
#include <type_traits>
#include <utility>

#include "annotations.h"
#include "unsafe.h"

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif

namespace tureen::safety {

// Stops the process without a message. The crash handler of ADR 0004 keeps
// the report.
[[noreturn]] inline void trap() noexcept {
#if defined(__clang__) || defined(__GNUC__)
  __builtin_trap();
#elif defined(_MSC_VER)
  __fastfail(7);
#else
  std::abort();
#endif
}

// ---- size arithmetic on external input ----

// Returns the sum, or nullopt if it does not fit in T.
template <class T>
std::optional<T> checked_add(T a, T b) noexcept {
  static_assert(std::is_integral_v<T> && !std::is_same_v<T, bool>, "integer types only");
  if constexpr (std::is_unsigned_v<T>) {
    if (a > std::numeric_limits<T>::max() - b) return std::nullopt;
  } else {
    if (b > 0 ? a > std::numeric_limits<T>::max() - b : a < std::numeric_limits<T>::min() - b)
      return std::nullopt;
  }
  return static_cast<T>(a + b);
}

// Returns the product, or nullopt if it does not fit in T.
template <class T>
std::optional<T> checked_mul(T a, T b) noexcept {
  static_assert(std::is_integral_v<T> && !std::is_same_v<T, bool>, "integer types only");
  constexpr T hi = std::numeric_limits<T>::max();
  if constexpr (std::is_unsigned_v<T>) {
    if (a != 0 && b > hi / a) return std::nullopt;
  } else {
    constexpr T lo = std::numeric_limits<T>::min();
    if (a > 0) {
      if (b > 0 ? a > hi / b : b < lo / a) return std::nullopt;
    } else if (b > 0) {
      if (a < lo / b) return std::nullopt;
    } else if (a != 0 && b < hi / a) {
      return std::nullopt;
    }
  }
  return static_cast<T>(a * b);
}

// ---- spans ----

template <class T>
class Span;

template <class X>
struct IsSpan : std::false_type {};
template <class U>
struct IsSpan<Span<U>> : std::true_type {};

// A view of `size()` contiguous elements. It does not own them. There is no
// public (pointer, length) constructor: build it from a container or array,
// or use from_raw in a marked region that proves the length.
template <class T>
class Span {
 public:
  using element_type = T;

  constexpr Span() noexcept = default;

  // Span<U> to Span<const U>.
  template <class U, std::enable_if_t<std::is_same_v<std::remove_cv_t<U>, std::remove_cv_t<T>> &&
                                      std::is_convertible_v<U *, T *>, int> = 0>
  constexpr Span(Span<U> other) noexcept : data_(other.data()), size_(other.size()) {}

  // From a vector, std::array, std::string, std::string_view or C array.
  template <class C, std::enable_if_t<!IsSpan<std::remove_cv_t<std::remove_reference_t<C>>>::value, int> = 0>
  constexpr Span(C &&c TUREEN_LIFETIMEBOUND,
                 std::enable_if_t<std::is_same_v<std::remove_cv_t<std::remove_pointer_t<decltype(std::data(c))>>,
                                                  std::remove_cv_t<T>> &&
                                      std::is_convertible_v<decltype(std::data(c)), T *>,
                                  std::nullptr_t> = nullptr) noexcept
      : data_(std::data(c)), size_(std::size(c)) {}

  // The caller proves that p points to n valid elements.
  static constexpr Span from_raw(T *p, std::size_t n) noexcept {
    Span s;
    s.data_ = p;
    s.size_ = n;
    return s;
  }

  constexpr T *data() const noexcept { return data_; }
  constexpr std::size_t size() const noexcept { return size_; }
  constexpr bool empty() const noexcept { return size_ == 0; }
  constexpr T *begin() const noexcept { return data_; }
  T *end() const noexcept {
    // SAFETY: data_ points to size_ valid elements (class invariant), so
    // data_ + size_ is the one-past-the-end pointer of that range.
    TUREEN_UNSAFE_BEGIN("one past the end pointer");
    return data_ + size_;
    TUREEN_UNSAFE_END();
  }

 private:
  T *data_ = nullptr;
  std::size_t size_ = 0;
};

// Pointer to element i, or nullptr if i is out of range.
template <class T>
T *try_at(Span<T> s, std::size_t i) noexcept {
  if (i >= s.size()) return nullptr;
  // SAFETY: i < s.size() was checked above and s covers size() valid elements.
  TUREEN_UNSAFE_BEGIN("index checked against the span size");
  return s.data() + i;
  TUREEN_UNSAFE_END();
}

// Element i. Traps if i is out of range, in every build.
template <class T>
T &at(Span<T> s, std::size_t i) noexcept {
  T *p = try_at(s, i);
  if (p == nullptr) trap();
  return *p;
}

// The `count` elements from `offset`, or nullopt if they do not fit.
template <class T>
std::optional<Span<T>> try_subspan(Span<T> s, std::size_t offset, std::size_t count) noexcept {
  if (offset > s.size() || count > s.size() - offset) return std::nullopt;
  // SAFETY: offset <= size() and count <= size() - offset were checked, so
  // the result lies inside the original range.
  TUREEN_UNSAFE_BEGIN("subrange checked against the span size");
  return Span<T>::from_raw(s.data() + offset, count);
  TUREEN_UNSAFE_END();
}

// Like try_subspan, but traps on error in every build.
template <class T>
Span<T> subspan(Span<T> s, std::size_t offset, std::size_t count) noexcept {
  std::optional<Span<T>> r = try_subspan(s, offset, count);
  if (!r) trap();
  return *r;
}

// Copies src into the front of dst. Returns false and copies nothing if src
// is longer than dst. The ranges may overlap.
template <class T>
bool try_copy(Span<T> dst, Span<std::add_const_t<T>> src) noexcept {
  static_assert(!std::is_const_v<T>, "cannot copy into const elements");
  static_assert(std::is_trivially_copyable_v<T>, "trivially copyable elements only");
  if (src.size() > dst.size()) return false;
  if (src.empty()) return true;
  // SAFETY: both spans cover their sizes, src.size() <= dst.size() was
  // checked, and T is trivially copyable. memmove allows overlap.
  TUREEN_UNSAFE_BEGIN("bounded copy between two spans");
  std::memmove(dst.data(), src.data(), src.size() * sizeof(T));
  TUREEN_UNSAFE_END();
  return true;
}

// Like try_copy, but traps on a size mismatch in every build.
template <class T>
void copy(Span<T> dst, Span<std::add_const_t<T>> src) noexcept {
  if (!try_copy(dst, src)) trap();
}

}  // namespace tureen::safety
