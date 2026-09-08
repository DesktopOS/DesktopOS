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

// Static AArch64 TLS descriptor resolver. x0 points to the two-word descriptor;
// return its precomputed thread-pointer offset from the second word.
// The TLS descriptor convention preserves every register except x0.
.global __desktop_tlsdesc_static
.type __desktop_tlsdesc_static,@function
__desktop_tlsdesc_static:
    ldr x0, [x0, #8]
    ret
.size __desktop_tlsdesc_static, . - __desktop_tlsdesc_static
