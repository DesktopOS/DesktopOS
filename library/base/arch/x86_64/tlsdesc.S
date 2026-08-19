/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Thread local storage descriptors
 *   Desktop Base Library
 **********************************************************/
.intel_syntax noprefix

// An object with no .note.GNU-stack is taken to want an executable stack, and one such object makes
// the whole image's stack executable. The compiler emits this for the C++ translation units; an
// assembly one has to say so itself.
.section .note.GNU-stack,"",@progbits

.text

// The counterpart of the aarch64 file beside this one, and nothing here calls it: this compiler
// emits the older module-and-offset pair for thread local storage on x86-64, and only emits a
// descriptor when asked. It is here because the loader applies the same relocation on both
// architectures, so the answer to it exists on both.
//
// The descriptor is two words, the argument is the second, and the convention is the descriptor's
// own: the address arrives in rax rather than rdi, the offset from the thread pointer goes back in
// rax, and every other register belongs to the caller.
.global __desktop_tlsdesc_static
.type __desktop_tlsdesc_static,@function
__desktop_tlsdesc_static:
    mov rax, [rax + 8]
    ret
.size __desktop_tlsdesc_static, . - __desktop_tlsdesc_static
