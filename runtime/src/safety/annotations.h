// Compiler annotations for the C++ safety profile (Layers 1 and 2).
// The thread-safety macros follow the Clang documentation
// (https://clang.llvm.org/docs/ThreadSafetyAnalysis.html) with a TUREEN_
// prefix. They expand to nothing outside Clang.
#pragma once

#if defined(__clang__)
#define TUREEN_TSA_(x) __attribute__((x))
#else
#define TUREEN_TSA_(x)
#endif

#define TUREEN_CAPABILITY(name) TUREEN_TSA_(capability(name))
#define TUREEN_SCOPED_CAPABILITY TUREEN_TSA_(scoped_lockable)
#define TUREEN_GUARDED_BY(x) TUREEN_TSA_(guarded_by(x))
#define TUREEN_PT_GUARDED_BY(x) TUREEN_TSA_(pt_guarded_by(x))
#define TUREEN_REQUIRES(...) TUREEN_TSA_(requires_capability(__VA_ARGS__))
#define TUREEN_ACQUIRE(...) TUREEN_TSA_(acquire_capability(__VA_ARGS__))
#define TUREEN_TRY_ACQUIRE(...) TUREEN_TSA_(try_acquire_capability(__VA_ARGS__))
#define TUREEN_RELEASE(...) TUREEN_TSA_(release_capability(__VA_ARGS__))
#define TUREEN_EXCLUDES(...) TUREEN_TSA_(locks_excluded(__VA_ARGS__))
#define TUREEN_ASSERT_CAPABILITY(x) TUREEN_TSA_(assert_capability(x))
#define TUREEN_RETURN_CAPABILITY(x) TUREEN_TSA_(lock_returned(x))
#define TUREEN_NO_THREAD_SAFETY_ANALYSIS TUREEN_TSA_(no_thread_safety_analysis)

// Marks a parameter whose lifetime the return value or the object depends on.
// Put it after the parameter name: `Span(C &&c TUREEN_LIFETIMEBOUND)`.
#if defined(__clang__) && defined(__has_cpp_attribute)
#if __has_cpp_attribute(clang::lifetimebound)
#define TUREEN_LIFETIMEBOUND [[clang::lifetimebound]]
#endif
#endif
#ifndef TUREEN_LIFETIMEBOUND
#define TUREEN_LIFETIMEBOUND
#endif
