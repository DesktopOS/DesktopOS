#pragma once

// glibc's backtrace functions, which programs use to report where they are, such as when a check
// fails. mlibc has the header only in its glibc option, which this system does not build, and finds
// the unwinder there by loading libgcc_s; here the unwinder is part of the base library. See
// base/mlibc/execinfo.cpp.
#ifdef __cplusplus
extern "C" {
#endif

int backtrace(void **__buffer, int __size);
char **backtrace_symbols(void *const *__buffer, int __size);
void backtrace_symbols_fd(void *const *__buffer, int __size, int __fd);

#ifdef __cplusplus
}
#endif
