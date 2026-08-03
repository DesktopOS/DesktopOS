/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process entry point
 *   Desktop Core Library
 **********************************************************/
.intel_syntax noprefix

# An object with no .note.GNU-stack is taken to want an executable stack, and one such object makes
# the whole image's stack executable. The compiler emits this for the C++ translation units; an
# assembly one has to say so itself.
.section .note.GNU-stack,"",@progbits

.text
.extern startProcess

.global _start
.type _start,@function
_start:
    # The kernel enters here in ring three with rsp at the top of the stack it mapped and nothing
    # pushed. That top is page aligned, so rsp is already a multiple of sixteen -- which is one word
    # off from what the System V ABI calls aligned. The ABI wants rsp to be a multiple of sixteen at
    # the call instruction, which leaves a function eight past that on entry once the return address
    # is pushed. A compiler writing this entry point assumes it was reached that way and adjusts for
    # the eight that is not there, putting every call it goes on to make one word out and the first
    # aligned spill on a fault. So the alignment is done here, where what the kernel did is known.
    #
    # The and is also what keeps this right if the kernel ever starts leaving something on the
    # stack: whatever is there, the call below is aligned.
    and rsp, -16

    # A null frame pointer stops a debugger from walking past the entry point into the zeroed stack
    # behind it.
    xor rbp, rbp

    call startProcess

    # Not reached: startProcess exits the process. There is no return address here for it to use if
    # it ever did return.
    ud2
