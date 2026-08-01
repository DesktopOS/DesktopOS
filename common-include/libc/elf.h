/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   <elf.h> -- llvm-libc's, plus what its version does not cover yet
 **********************************************************/
/*
 * llvm-libc's <elf.h> is a work in progress: about 200 definitions against the
 * roughly 900 musl's carried. What it is missing is not obscure -- the x86_64
 * relocation types, the GNU extensions, and the field-extraction macros -- and
 * this kernel is an ELF loader, so it needs all of them.
 *
 * The list below is exactly what runtime/ElfExecutable.cpp and libunwind
 * reference and llvm-libc does not define, so it should shrink to nothing as
 * upstream fills its header in. The #ifndef guards mean nothing here has to
 * change when that happens; a definition simply stops being reached.
 *
 * Values are from the System V x86_64 psABI and the GNU extensions, the same
 * source musl's numbers came from.
 */
#pragma once
#include_next <elf.h>

/* Field extraction from Elf64_Rela::r_info and Elf64_Sym::st_info. */
#ifndef ELF64_R_SYM
#define ELF64_R_SYM(i) ((i) >> 32)
#endif
#ifndef ELF64_R_TYPE
#define ELF64_R_TYPE(i) ((i) & 0xffffffff)
#endif
#ifndef ELF64_ST_BIND
#define ELF64_ST_BIND(i) ((i) >> 4)
#endif

/* GNU extensions. PT_GNU_EH_FRAME is how libunwind finds the unwind tables,
 * and is the reason kernel/io/interop.cpp implements dl_iterate_phdr. */
#ifndef PT_GNU_EH_FRAME
#define PT_GNU_EH_FRAME 0x6474e550
#endif
#ifndef DT_GNU_HASH
#define DT_GNU_HASH 0x6ffffef5
#endif

/* x86_64 relocations. Only the four the loader's switch handles; see the
 * REL_* aliases in kernel/include/private/runtime.h that map onto them. */
#ifndef R_X86_64_64
#define R_X86_64_64 1
#endif
#ifndef R_X86_64_GLOB_DAT
#define R_X86_64_GLOB_DAT 6
#endif
#ifndef R_X86_64_JUMP_SLOT
#define R_X86_64_JUMP_SLOT 7
#endif
#ifndef R_X86_64_RELATIVE
#define R_X86_64_RELATIVE 8
#endif
