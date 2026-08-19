/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Thread local storage descriptors
 *   Desktop Base Library
 **********************************************************/

// An object with no .note.GNU-stack is taken to want an executable stack, and one such object makes
// the whole image's stack executable. The compiler emits this for the C++ translation units; an
// assembly one has to say so itself.
.section .note.GNU-stack,"",@progbits

.text

// What a thread local access calls, on the architecture where the compiler asks for one.
//
// A descriptor is two words the loader fills in: a function to call and an argument for it. The
// compiler emits a call through the first with the descriptor's own address in x0, and expects the
// offset of the variable from the thread pointer back in x0. That indirection exists so that an
// object loaded after the program started can be given a different function -- one that allocates a
// block on first use. Nothing here loads objects after start-up, so every descriptor gets this one
// and the answer is the word the loader already worked out.
//
// The calling convention is the descriptor's own and not AAPCS64: everything except x0 is the
// caller's, because the call sites are inside ordinary expressions and nothing was spilled for
// them. Two instructions are what keeps that honest.
.global __desktop_tlsdesc_static
.type __desktop_tlsdesc_static,@function
__desktop_tlsdesc_static:
    ldr x0, [x0, #8]
    ret
.size __desktop_tlsdesc_static, . - __desktop_tlsdesc_static
