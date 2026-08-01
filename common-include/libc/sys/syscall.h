/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   <sys/syscall.h> -- kernel-owned, not generated from llvm-libc
 **********************************************************/
/*
 * llvm-libc's generated <sys/syscall.h> is 587 lines of
 *
 *     #define SYS_gettid __NR_gettid
 *
 * i.e. it forwards every name to the Linux kernel's own numbering, which
 * arrives from Linux headers that do not exist here. The macros are therefore
 * all defined and none of them usable, which is worse than absent: code that
 * tests `#ifdef SYS_gettid` takes the branch and then fails to compile on
 * __NR_gettid. That is exactly what happened.
 *
 * Only one name is ever wanted. libc++abi's cxa_guard.cpp checks for
 * SYS_gettid to decide whether it can identify the running thread, and
 * kernel/runtime/syscall.cpp answers it. Keeping the header to that single
 * definition keeps the ifdef honest: everything else is genuinely not offered.
 *
 * The value is arbitrary -- nothing outside this kernel sees it -- but matches
 * Linux's x86_64 number so that a reader recognises it.
 */
#pragma once

#define SYS_gettid 186
