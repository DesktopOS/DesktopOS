/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   <sys/mman.h> -- kernel-owned, not generated from llvm-libc
 **********************************************************/
/*
 * llvm-libc's <sys/mman.h> is unusable off Linux. Its macro header opens with
 *
 *     #if __has_include(<linux/mman.h>)
 *     #include <linux/mman.h>
 *     #else
 *     #error "cannot use <sys/mman.h> without proper system headers."
 *     #endif
 *
 * because the arch-specific flag values are the Linux kernel's to define. There
 * is no ".. and otherwise" branch to fall into, so this header is written out
 * rather than generated. Unlike <time.h> next door there is no #include_next:
 * the generated version cannot be reached at all.
 *
 * The only consumer is dlmalloc. kernel/memory/interop.cpp implements mmap and
 * munmap against the kernel's own page allocator and validates its arguments
 * against exactly the flags below, so this is the whole surface that is
 * meaningful here -- not a subset of a larger POSIX one.
 */
#pragma once
#include <__llvm-libc-common.h>
#include <llvm-libc-types/off_t.h>
#include <llvm-libc-types/size_t.h>

/* Values follow Linux's, for the same reason the clock ids in ../time.h do:
 * nothing outside this kernel depends on them, so familiarity is the only
 * criterion. */
#define PROT_NONE 0
#define PROT_READ 1
#define PROT_WRITE 2
#define PROT_EXEC 4

#define MAP_SHARED 0x01
#define MAP_PRIVATE 0x02
#define MAP_FIXED 0x10
#define MAP_ANONYMOUS 0x20
#define MAP_ANON MAP_ANONYMOUS

#define MAP_FAILED ((void *)-1)

__BEGIN_C_DECLS

void *mmap(void *, size_t, int, int, int, off_t) __NOEXCEPT;
int munmap(void *, size_t) __NOEXCEPT;

__END_C_DECLS
