/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process entry point
 *   Desktop Base Library
 **********************************************************/

// An object with no .note.GNU-stack is taken to want an executable stack, and one such object makes
// the whole image's stack executable. The compiler emits this for the C++ translation units; an
// assembly one has to say so itself.
.section .note.GNU-stack,"",@progbits

.text
.extern main
.extern __mlibc_entry

.global _start
.type _start,@function
_start:
    // sp is the System V initial stack the kernel laid out in Process::buildEntryStack: the
    // argument count, the argument and environment vectors, and the auxiliary vector. It is passed
    // on untouched, because the C library reads all of that from it.
    //
    // In particular it is not realigned. The kernel hands it over already a multiple of sixteen, so
    // there is nothing to correct, and rounding it down would cut into the vectors.
    mov x0, sp
    adrp x1, main
    add x1, x1, #:lo12:main

    // A null frame pointer and no link register stop a debugger from walking past the entry point
    // into the zeroed stack behind it.
    mov x29, xzr
    mov x30, xzr

    bl __mlibc_entry

    // Not reached: __mlibc_entry calls exit with what main returned. The link register was cleared
    // above, so there is nothing for it to return through if it ever did return.
    brk #0
