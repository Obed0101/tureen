// The unsafe marker of the C++ safety profile (Layer 1).
// Normative text: specs/security/CPP_SAFETY_PROFILE.md#the-unsafe-marker.
//
// Code that must break a safe-subset rule sits inside a marked region:
//
//   // SAFETY: why every operation in the region is sound, and which
//   // invariant the caller must keep.
//   TUREEN_UNSAFE_BEGIN("short reason");
//   ...
//   TUREEN_UNSAFE_END();
//
// Under Clang the pair expands to `#pragma clang unsafe_buffer_usage`, which
// silences -Wunsafe-buffer-usage inside the region. Other compilers see
// nothing. For clang-tidy, put NOLINTBEGIN and NOLINTEND comments inside the
// same region; scripts/check-unsafe-markers.py rejects any suppression
// outside a region. The marker is a review tool. It does not make code safe.
// Changes to this file need security review (.github/CODEOWNERS).
#pragma once

#if defined(__clang__) && defined(__has_warning)
#if __has_warning("-Wunsafe-buffer-usage")
#define TUREEN_UNSAFE_BEGIN(reason) _Pragma("clang unsafe_buffer_usage begin")
#define TUREEN_UNSAFE_END() _Pragma("clang unsafe_buffer_usage end")
#endif
#endif

#ifndef TUREEN_UNSAFE_BEGIN
#define TUREEN_UNSAFE_BEGIN(reason)
#define TUREEN_UNSAFE_END()
#endif
