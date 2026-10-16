/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   <unistd.h> -- llvm-libc's, plus the _SC_ ids it only defines for Linux
 **********************************************************/
/*
 * Same situation as ../time.h: llvm-libc declares sysconf in every
 * configuration, but puts the _SC_ selectors it takes in
 * llvm-libc-macros/linux/unistd-macros.h, which this target never reaches.
 *
 * Two things need them. kernel/runtime/libc.cpp implements sysconf and switches
 * on them, and libc++'s thread.cpp asks for _SC_NPROCESSORS_ONLN to answer
 * std::thread::hardware_concurrency. The values match Linux's, which is where
 * llvm-libc's numbering comes from.
 *
 * Everything else arrives through #include_next from the generated header.
 */
#pragma once
#include_next <unistd.h>

/*
 * llvm-libc spells its raw syscall entry point __llvm_libc_syscall and does not
 * declare the traditional variadic syscall() at all. libc++abi's
 * cxa_guard_impl.h calls the traditional one -- guarded by #ifdef SYS_gettid,
 * which ../sys/syscall.h defines -- so the declaration has to come from
 * somewhere. kernel/runtime/syscall_shim.cpp implements it.
 */
__BEGIN_C_DECLS
long syscall(long, ...) __NOEXCEPT;
__END_C_DECLS

#ifndef _SC_PAGESIZE
#define _SC_PAGESIZE 1
#define _SC_PAGE_SIZE _SC_PAGESIZE
#define _SC_NPROCESSORS_CONF 2
#define _SC_NPROCESSORS_ONLN 3
#endif
