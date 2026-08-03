.intel_syntax noprefix

#include <internal/asmoffsets.h>

#define WaitCommitted 0
#define Waiting 1

.macro start_exception
.cfi_startproc simple
.cfi_signal_frame
    sub rsp, TrPreviousIrql
    and rsp, 0xfffffffffffffff0
.cfi_def_cfa rsp, SizeofTr
.cfi_rel_offset rsp, TrRsp
.cfi_rel_offset rip, TrRip
    mov qword ptr [rsp+TrRax], rax
.cfi_rel_offset rax, TrRax
    mov qword ptr [rsp+TrRcx], rcx
.cfi_rel_offset rcx, TrRcx
    mov qword ptr [rsp+TrRdx], rdx
.cfi_rel_offset rdx, TrRdx
    mov qword ptr [rsp+TrRsi], rsi
.cfi_rel_offset rsi, TrRsi
    mov qword ptr [rsp+TrRdi], rdi
.cfi_rel_offset rdi, TrRdi
    mov qword ptr [rsp+TrR8], r8
.cfi_rel_offset r8, TrR8
    mov qword ptr [rsp+TrR9], r9
.cfi_rel_offset r9, TrR9
    mov qword ptr [rsp+TrR10], r10
.cfi_rel_offset r10, TrR10
    mov qword ptr [rsp+TrR11], r11
.cfi_rel_offset r11, TrR11
    movaps [rsp+TrXmm0], xmm0
.cfi_rel_offset xmm0, TrXmm0
    movaps [rsp+TrXmm1], xmm1
.cfi_rel_offset xmm1, TrXmm1
    movaps [rsp+TrXmm2], xmm2
.cfi_rel_offset xmm2, TrXmm2
    movaps [rsp+TrXmm3], xmm3
.cfi_rel_offset xmm3, TrXmm3
    movaps [rsp+TrXmm4], xmm4
.cfi_rel_offset xmm4, TrXmm4
    movaps [rsp+TrXmm5], xmm5
.cfi_rel_offset xmm5, TrXmm5
    movaps [rsp+TrXmm6], xmm6
.cfi_rel_offset xmm6, TrXmm6
    movaps [rsp+TrXmm7], xmm7
.cfi_rel_offset xmm7, TrXmm7
    movaps [rsp+TrXmm8], xmm8
.cfi_rel_offset xmm8, TrXmm8
    movaps [rsp+TrXmm9], xmm9
.cfi_rel_offset xmm9, TrXmm9
    movaps [rsp+TrXmm10], xmm10
.cfi_rel_offset xmm10, TrXmm10
    movaps [rsp+TrXmm11], xmm11
.cfi_rel_offset xmm11, TrXmm11
    movaps [rsp+TrXmm12], xmm12
.cfi_rel_offset xmm12, TrXmm12
    movaps [rsp+TrXmm13], xmm13
.cfi_rel_offset xmm13, TrXmm13
    movaps [rsp+TrXmm14], xmm14
.cfi_rel_offset xmm14, TrXmm14
    movaps [rsp+TrXmm15], xmm15
.cfi_rel_offset xmm15, TrXmm15

    # Every handler below reads the processor control block through gs, so a trap that arrived from
    # user mode has to swap in the kernel gs base before any of them runs. The saved cs is the only
    # thing that says where the trap came from: its low two bits are the interrupted privilege
    # level, so a non-zero value means ring three.
    #
    # Reading the frame does not itself need gs, which is why this can wait until after the register
    # saves rather than racing them.
    #
    # A non-maskable interrupt arriving between the processor's own ring change and this instruction
    # would see kernel cs with the user gs base still loaded, and would not swap. That window is
    # inherent to entering through a gate and is left open deliberately: nmi is only raised here to
    # stop the other processors during a panic.
    test byte ptr [rsp+TrCs], 3
    jz 1f
    swapgs
1:
    mov rdi, rsp
    cld
.endm


.macro end_exception
    mov rax, qword ptr [rsp+TrRax]
    mov rcx, qword ptr [rsp+TrRcx]
    mov rdx, qword ptr [rsp+TrRdx]
    mov rsi, qword ptr [rsp+TrRsi]
    mov rdi, qword ptr [rsp+TrRdi]
    mov r8, qword ptr [rsp+TrR8]
    mov r9, qword ptr [rsp+TrR9]
    mov r10, qword ptr [rsp+TrR10]
    mov r11, qword ptr [rsp+TrR11]
    movaps xmm0, [rsp+TrXmm0]
    movaps xmm1, [rsp+TrXmm1]
    movaps xmm2, [rsp+TrXmm2]
    movaps xmm3, [rsp+TrXmm3]
    movaps xmm4, [rsp+TrXmm4]
    movaps xmm5, [rsp+TrXmm5]
    movaps xmm6, [rsp+TrXmm6]
    movaps xmm7, [rsp+TrXmm7]
    movaps xmm8, [rsp+TrXmm8]
    movaps xmm9, [rsp+TrXmm9]
    movaps xmm10, [rsp+TrXmm10]
    movaps xmm11, [rsp+TrXmm11]
    movaps xmm12, [rsp+TrXmm12]
    movaps xmm13, [rsp+TrXmm13]
    movaps xmm14, [rsp+TrXmm14]
    movaps xmm15, [rsp+TrXmm15]

    # Restore the user gs base if this frame is on its way back to ring three. The general purpose
    # registers are already reloaded, but neither test nor swapgs disturbs them, and the flags this
    # clobbers are about to be replaced wholesale by iretq.
    test byte ptr [rsp+TrCs], 3
    jz 1f
    swapgs
1:
    add rsp, TrRip
 .cfi_def_cfa_offset SizeofTr - TrRip
    iretq
.cfi_endproc
.endm


.macro start_function name
.global \name
.type \name,@function
\name:
.endm


#define define_exception(num, handler) \
.extern handler; \
start_function _ZN7desktop6kernel11exception ## num ## Ev; \
    start_exception; \
    call handler; \
    end_exception


#define define_interrupt(num, handler) \
.extern handler; \
start_function _ZN7desktop6kernel11interrupt ## num ## Ev; \
    start_exception; \
    mov rax, cr8; \
    mov qword ptr [rsp+TrPreviousIrql], rax; \
    mov eax, 0x ## num ## ; \
    shr eax, 4; \
    mov cr8, rax; \
    sti; \
    mov rsi, 0x ## num ## ; \
    call handler; \
    cli; \
    mov rax, qword ptr [rsp+TrPreviousIrql] ; \
    mov cr8, rax; \
    lea rax, _ZN7desktop6kernel8ApicBaseE; \
    mov rdx, qword ptr [rax]; \
    mov dword ptr [rdx+0xb0], 0; \
    end_exception


define_exception(00, _ZN7desktop6kernel18divideErrorHandlerEPNS0_9TrapFrameE)
define_exception(01, _ZN7desktop6kernel12debugHandlerEPNS0_9TrapFrameE)
define_exception(03, _ZN7desktop6kernel17breakpointHandlerEPNS0_9TrapFrameE)
define_exception(04, _ZN7desktop6kernel15overflowHandlerEPNS0_9TrapFrameE)
define_exception(05, _ZN7desktop6kernel25boundRangeExceededHandlerEPNS0_9TrapFrameE)
define_exception(06, _ZN7desktop6kernel20invalidOpcodeHandlerEPNS0_9TrapFrameE)
define_exception(07, _ZN7desktop6kernel25deviceNotAvailableHandlerEPNS0_9TrapFrameE)
define_exception(08, _ZN7desktop6kernel18doubleFaultHandlerEPNS0_9TrapFrameE)
define_exception(0a, _ZN7desktop6kernel17invalidTssHandlerEPNS0_9TrapFrameE)
define_exception(0b, _ZN7desktop6kernel24segmentNotPresentHandlerEPNS0_9TrapFrameE)
define_exception(0c, _ZN7desktop6kernel17stackFaultHandlerEPNS0_9TrapFrameE)
define_exception(0d, _ZN7desktop6kernel24generalProtectionHandlerEPNS0_9TrapFrameE)
define_exception(0e, _ZN7desktop6kernel16pageFaultHandlerEPNS0_9TrapFrameE)
define_exception(10, _ZN7desktop6kernel31x87FpuFloatingPointErrorHandlerEPNS0_9TrapFrameE)
define_exception(11, _ZN7desktop6kernel21alignmentCheckHandlerEPNS0_9TrapFrameE)
define_exception(12, _ZN7desktop6kernel19machineCheckHandlerEPNS0_9TrapFrameE)
define_exception(13, _ZN7desktop6kernel33simdFloatingPointExceptionHandlerEPNS0_9TrapFrameE)
define_exception(14, _ZN7desktop6kernel30virtualizationExceptionHandlerEPNS0_9TrapFrameE)
define_interrupt(20, _ZN7desktop6kernel3Dpc7handlerEPNS0_9TrapFrameE)
define_interrupt(30, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(31, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(32, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(33, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(34, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(35, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(36, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(37, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(38, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(39, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(3a, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(3b, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(3c, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(3d, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(3e, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(3f, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(d0, _ZN7desktop6kernel12timerHandlerEPNS0_9TrapFrameE)
define_interrupt(e0, _ZN7desktop6kernel10ipiHandlerEPNS0_9TrapFrameE)


.extern _ZN7desktop6kernel10nmiHandlerEPNS0_9TrapFrameE
start_function _ZN7desktop6kernel12nmiInterruptEv
    start_exception
    mov rax, cr8
    mov qword ptr [rsp+TrPreviousIrql], rax
    mov eax, 0xf
    mov cr8, rax
    call _ZN7desktop6kernel10nmiHandlerEPNS0_9TrapFrameE
    mov rax, qword ptr [rsp+TrPreviousIrql]
    mov cr8, rax
    end_exception


# System call entry, reached by int 0x80 through a descriptor privilege level 3 trap gate.
#
# It is a trap gate rather than an interrupt gate, so the interrupt flag survives the transition and
# a call can be preempted like any other kernel work. Nothing here has to raise the interrupt
# protection level: a call runs at passive level, which is what lets it take the same locks the rest
# of the kernel does.
.extern _ZN7desktop6kernel17systemCallHandlerEPNS0_9TrapFrameE
start_function _ZN7desktop6kernel15systemCallEntryEv
    start_exception
    call _ZN7desktop6kernel17systemCallHandlerEPNS0_9TrapFrameE
    end_exception


start_function _ZN7desktop6kernel17kernelThreadStartEv
.cfi_startproc
.cfi_def_cfa rsp, 8

    # Call thread function
    mov rbx, qword ptr gs:PcbCurrentThread
    mov rdi, qword ptr [rbx+ThContext]
    call [rbx+ThFunction]

    # Save return code
    mov qword ptr [rbx+ThReturnCode], rax

    # Terminate thread
    mov rdi, rbx
    call _ZN7desktop6kernel6Thread13terminateSelfEv
.cfi_endproc


start_function _ZN7desktop6kernel18schedulerInterruptEv
    start_exception

    # Raise IRQL to dispatch
    mov rax, cr8
    mov qword ptr [rsp+TrPreviousIrql], rax
    mov eax, 2
    mov cr8, rax
    sti

    # Get current thread, which is null early in boot
    mov rax, qword ptr gs:PcbCurrentThread
    mov r12, rax
    test rax, rax
    jz select_thread

    # Store non-volatile registers
    mov rcx, qword ptr [rax+ThNvContext]
    mov qword ptr [rcx+NvRbx], rbx
    mov qword ptr [rcx+NvRbp], rbp
    mov qword ptr [rcx+NvR12], r12
    mov qword ptr [rcx+NvR13], r13
    mov qword ptr [rcx+NvR14], r14
    mov qword ptr [rcx+NvR15], r15

    # Store current stack pointer
    mov qword ptr [rax+ThKernelStackPointer], rsp

select_thread:
    call _ZN7desktop6kernel6Thread12selectThreadEv

    # Current thread is now the new thread to run
    mov rax, qword ptr gs:PcbCurrentThread

    # Restore rsp from new thread
    mov rsp, qword ptr [rax+ThKernelStackPointer]

    # If the previous thread is in the WaitCommitted state, transition it now to the Waiting state
    # since the stack has been switched.
    test r12, r12
    jz restore_thread
    cmp dword ptr [r12+ThState], WaitCommitted
    jne restore_thread
    sfence
    mov dword ptr [r12+ThState], Waiting

    # Restore non-volatile registers from new thread
restore_thread:
    mov rcx, qword ptr [rax+ThNvContext]
    mov rbx, qword ptr [rcx+NvRbx]
    mov rbp, qword ptr [rcx+NvRbp]
    mov r12, qword ptr [rcx+NvR12]
    mov r13, qword ptr [rcx+NvR13]
    mov r14, qword ptr [rcx+NvR14]
    mov r15, qword ptr [rcx+NvR15]

    # Restore IRQL
    cli
    mov rax, qword ptr [rsp+TrPreviousIrql]
    mov cr8, rax

    # EOI
    lea rax, _ZN7desktop6kernel8ApicBaseE
    mov rdx, qword ptr [rax]
    mov dword ptr [rdx+0xb0], 0
    end_exception


.global _ZN7desktop6kernel17spuriousInterruptEv
_ZN7desktop6kernel17spuriousInterruptEv:
    iretq


.extern _ZN7desktop6kernel21unexpectedTrapHandlerEPNS0_9TrapFrameE
start_function _ZN7desktop6kernel14unexpectedTrapEv
    start_exception
    mov rax, cr8
    mov qword ptr [rsp+TrPreviousIrql], rax
    call _ZN7desktop6kernel21unexpectedTrapHandlerEPNS0_9TrapFrameE
    end_exception
