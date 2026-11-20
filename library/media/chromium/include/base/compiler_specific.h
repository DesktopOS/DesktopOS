// The attributes and annotations of Chromium's base/compiler_specific.h that its media code uses.
#pragma once

#define UNSAFE_BUFFERS(...) __VA_ARGS__
#define UNSAFE_TODO(...) __VA_ARGS__
#define LIFETIME_BOUND [[clang::lifetimebound]]
#define NOINLINE [[clang::noinline]]
#define ALWAYS_INLINE inline __attribute__((always_inline))
#define GSL_POINTER [[gsl::Pointer]]
#define GSL_OWNER [[gsl::Owner]]
#define STACK_ALLOCATED()
#define RAW_PTR_EXCLUSION
#define PRINTF_FORMAT(format, arguments) __attribute__((format(printf, format, arguments)))
#define HAS_CPP_ATTRIBUTE(x) __has_cpp_attribute(x)
