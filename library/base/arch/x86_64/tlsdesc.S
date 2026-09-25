/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Thread local storage descriptors
 *   Desktop Base Library
 **********************************************************/
.intel_syntax noprefix

// An object without .note.GNU-stack is assumed to need an executable stack, and one such object makes
// the whole image's stack executable. The compiler emits the note for C++ translation units; assembly
// must declare it explicitly.
.section .note.GNU-stack,"",@progbits

.text

// Static x86-64 TLS descriptor resolver. The compiler emits the module-and-offset form for
// thread-local storage on x86-64 unless asked for descriptors, so nothing currently calls this; it
// exists because the loader applies the same relocation on both architectures.
//
// rax points to the two-word descriptor; return its precomputed thread-pointer offset from the
// second word in rax. The TLS descriptor convention preserves every other register.
.global __desktop_tlsdesc_static
.type __desktop_tlsdesc_static,@function
__desktop_tlsdesc_static:
    mov rax, [rax + 8]
    ret
.size __desktop_tlsdesc_static, . - __desktop_tlsdesc_static
