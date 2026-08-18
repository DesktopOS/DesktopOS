#pragma once

#ifdef DEBUG
#include <stdarg.h>
#include <stdio.h>
#endif

namespace desktop::kernel {

inline void kprintf(const char *fmt, ...) {
#ifdef DEBUG
  va_list args;
  va_start(args, fmt);
  vprintf(fmt, args); // or vfprintf(stderr, fmt, args) if desired
  va_end(args);
  puts("");
#endif
}

} // namespace desktop::kernel