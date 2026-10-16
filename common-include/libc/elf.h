/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   <elf.h> -- llvm-libc's, plus what its version does not cover yet
 **********************************************************/
/*
 * llvm-libc's <elf.h> is a work in progress: about 200 definitions against the
 * roughly 900 musl's carried, and PT_GNU_EH_FRAME is among the GNU extensions
 * it does not cover yet.
 *
 * The #ifndef guard means nothing here has to change when upstream fills its
 * header in; the definition simply stops being reached.
 *
 * The value is from the GNU extensions, the same source musl's numbers came
 * from.
 */
#pragma once
#include_next <elf.h>

/* How libunwind finds the unwind tables, and the reason
 * kernel/runtime/interop.cpp implements dl_iterate_phdr. */
#ifndef PT_GNU_EH_FRAME
#define PT_GNU_EH_FRAME 0x6474e550
#endif
