/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   <time.h> -- llvm-libc's, plus the clock ids it only defines for Linux
 **********************************************************/
/*
 * llvm-libc picks its time macros by target:
 *
 *     #if   defined(__AMDGPU__) || defined(__NVPTX__)  gpu/time-macros.h
 *     #elif defined(__linux__)                         linux/time-macros.h
 *     #elif defined(__ELF__)                           baremetal/time-macros.h
 *     ...
 *
 * This build defines __ELF__, so it lands in the baremetal set -- which defines
 * CLOCKS_PER_SEC and nothing else. The CLOCK_* ids live only in the Linux set,
 * because on Linux they have to agree with the kernel's own numbering.
 *
 * They are still needed. kernel/kernel/interop.cpp implements clock_gettime and
 * switches on them, and libc++'s chrono.cpp reads the monotonic clock. Since
 * nothing outside this kernel consumes the values, the numbering is ours to
 * choose; it follows Linux's purely so that anything ported in later sees
 * familiar constants.
 *
 * Everything else comes from the generated header via #include_next. This file
 * is found first because common-include/libc precedes the generated header
 * directory on the include path -- see kernel_include in the root meson.build.
 */
#pragma once
#include_next <time.h>

#ifndef CLOCK_REALTIME
#define CLOCK_REALTIME 0
#define CLOCK_MONOTONIC 1
#define CLOCK_PROCESS_CPUTIME_ID 2
#define CLOCK_THREAD_CPUTIME_ID 3
#define CLOCK_MONOTONIC_RAW 4
#define CLOCK_REALTIME_COARSE 5
#define CLOCK_MONOTONIC_COARSE 6
#define CLOCK_BOOTTIME 7
#endif
