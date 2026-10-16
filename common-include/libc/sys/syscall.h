/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   <sys/syscall.h> -- kernel-owned, not generated from llvm-libc
 **********************************************************/
/*
 * llvm-libc's generated <sys/syscall.h> is 587 lines of
 *
 *     #define SYS_gettid __NR_gettid
 *
 * i.e. it forwards every name to the Linux kernel's own numbering, which
 * come from Linux headers that do not exist here. The macros would all be
 * defined and none usable, which is worse than absent: code testing
 * `#ifdef SYS_gettid` would take the branch and fail to compile on __NR_gettid.
 *
 * Only one name is needed. libc++abi's cxa_guard.cpp checks for SYS_gettid to
 * decide whether it can identify the running thread, and
 * kernel/runtime/syscall_shim.cpp implements it. Defining only that keeps the
 * ifdef accurate.
 *
 * The value is arbitrary (nothing outside the kernel sees it) but matches
 * Linux's x86_64 number for recognizability.
 */
#pragma once

#define SYS_gettid 186
