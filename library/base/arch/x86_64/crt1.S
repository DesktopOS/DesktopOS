/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process entry point
 *   Desktop Base Library
 **********************************************************/
.intel_syntax noprefix

# An object with no .note.GNU-stack is taken to want an executable stack, and one such object makes
# the whole image's stack executable. The compiler emits this for the C++ translation units; an
# assembly one has to say so itself.
.section .note.GNU-stack,"",@progbits

.text
.extern main
.extern __mlibc_entry

.global _start
.type _start,@function
_start:
    # rsp is the System V initial stack the kernel laid out in Process::buildEntryStack: the
    # argument count, the argument and environment vectors, and the auxiliary vector. It is passed
    # on untouched, because the C library reads all of that from it.
    #
    # In particular it is not realigned. The kernel hands it over already a multiple of sixteen, so
    # there is nothing to correct, and rounding it down would cut into the vectors.
    mov rdi, rsp
    lea rsi, [rip + main]

    # A null frame pointer stops a debugger from walking past the entry point into the zeroed stack
    # behind it.
    xor rbp, rbp

    call __mlibc_entry

    # Not reached: __mlibc_entry calls exit with what main returned. There is no return address here
    # for it to use if it ever did return.
    ud2
