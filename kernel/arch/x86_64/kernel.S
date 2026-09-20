.intel_syntax noprefix

#include <arch/asmoffsets.h>

.macro save_registers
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
    # XSAVE leaves reserved header bytes untouched; every fresh stack image needs them zeroed.
    xor eax, eax
.irp offset, 512,520,528,536,544,552,560,568
    mov qword ptr [rsp+TrFpu+\offset], rax
.endr
    mov eax, 7
    xor edx, edx
    xsave64 [rsp+TrFpu]
    # Compiled handlers use the default control state, independent of the interrupted thread.
    fninit
    mov dword ptr [rsp+TrFpu-8], 0x1f80
    ldmxcsr [rsp+TrFpu-8]
    vzeroupper
.irp i, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
.cfi_rel_offset xmm\i, TrXmm + 16 * \i
.endr
.endm


.macro restore_registers
    mov eax, 7
    xor edx, edx
    xrstor64 [rsp+TrFpu]
    mov rax, qword ptr [rsp+TrRax]
    mov rcx, qword ptr [rsp+TrRcx]
    mov rdx, qword ptr [rsp+TrRdx]
    mov rsi, qword ptr [rsp+TrRsi]
    mov rdi, qword ptr [rsp+TrRdi]
    mov r8, qword ptr [rsp+TrR8]
    mov r9, qword ptr [rsp+TrR9]
    mov r10, qword ptr [rsp+TrR10]
    mov r11, qword ptr [rsp+TrR11]
.endm


.macro start_exception has_error=0
.cfi_startproc simple
.cfi_signal_frame
    # Normalize the hardware frame before relocating it below a 64-byte aligned XSAVE area.
.if !\has_error
    push 0
.endif
    push rax
    mov rax, rsp
    sub rsp, SizeofTr
    and rsp, -64
    mov qword ptr [rsp+TrRdx], rdx
.irp field, TrErrorCode,TrRip,TrCs,TrRflags,TrRsp,TrSs
    mov rdx, qword ptr [rax+8+\field-TrErrorCode]
    mov qword ptr [rsp+\field], rdx
.endr
    mov rdx, qword ptr [rsp+TrRdx]
    mov rax, qword ptr [rax]
.cfi_def_cfa rsp, SizeofTr
.cfi_rel_offset rsp, TrRsp
.cfi_rel_offset rip, TrRip
    save_registers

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
    # A thread that has been asked to terminate dies here, on its own way back to ring three. Every
    # exception and interrupt ends in this macro, and the system call entry does the same thing for
    # the same reason: this is the one point where the thread is running its own code at passive
    # level with nothing of the kernel's left on its stack to unwind.
    #
    # Only frames returning to ring three are asked. A kernel thread never leaves through one, and
    # the current thread pointer is null this early in boot, which is the same test.
    #
    # The interrupt flag is off here: every interrupt path restores cr8 and clears it before
    # reaching this, and the exceptions arrive through interrupt gates. terminateCurrentThread ends
    # in a halt waiting for the scheduler, so it has to be entered with interrupts on. It does not
    # return, so nothing below it runs.
    test byte ptr [rsp+TrCs], 3
    jz 2f
    mov rax, qword ptr gs:PcbCurrentThread
    test rax, rax
    jz 2f
    cmp byte ptr [rax+ThTerminate], 0
    je 2f
    sti
    call _ZN7desktop6kernel22terminateCurrentThreadEv
2:
    restore_registers

    # Restore the user gs base if this frame is on its way back to ring three, and say what ring
    # three's stack selector is rather than trusting the one the processor saved. The general
    # purpose registers are already reloaded, but neither of these disturbs them, and the flags the
    # test clobbers are about to be replaced wholesale by iretq.
    #
    # sysretq is why the selector cannot be trusted. AMD processors load ss from star without
    # forcing its requested privilege level to three, so a thread returned to ring three by a system
    # call runs with 0x38 where Intel processors and QEMU leave 0x3b. The value is harmless until
    # the next exception saves it and iretq loads it back: the requested privilege level of ss then
    # disagrees with cs, which is a general protection exception naming ss. This kernel gives ring
    # three one stack segment, so the selector is not information the frame has to carry.
    test byte ptr [rsp+TrCs], 3
    jz 1f
    mov qword ptr [rsp+TrSs], SelUserData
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
    start_exception ((0x ## num == 8) || ((0x ## num >= 0xa) && (0x ## num <= 0xe)) || (0x ## num == 0x11)); \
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

define_interrupt(40, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(41, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(42, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(43, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(44, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(45, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(46, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(47, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(48, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(49, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(4a, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(4b, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(4c, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(4d, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(4e, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(4f, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(50, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(51, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(52, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(53, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(54, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(55, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(56, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(57, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(58, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(59, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(5a, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(5b, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(5c, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(5d, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(5e, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(5f, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)

define_interrupt(60, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(61, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(62, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(63, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(64, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(65, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(66, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(67, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(68, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(69, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(6a, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(6b, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(6c, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(6d, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(6e, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(6f, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(70, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(71, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(72, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(73, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(74, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(75, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(76, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(77, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(78, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(79, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(7a, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(7b, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(7c, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(7d, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(7e, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
define_interrupt(7f, _ZN7desktop6kernel11isrDispatchEPNS0_9TrapFrameEi)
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


# System call entry, reached by the syscall instruction. IA32_LSTAR points here.
#
# syscall pushes nothing and switches no stack. It leaves the return address in rcx, the caller's
# flags in r11 masked by IA32_FMASK, and rsp still on the user stack -- so the frame the rest of the
# kernel works in terms of is built here rather than by the processor. Everything the frame needs is
# either in a register or in the processor control block, which is why the swapgs comes first.
#
# The interrupt flag is one of the ones IA32_FMASK clears, so nothing can arrive between there and
# the kernel stack. A call itself runs at passive level with interrupts on, which is what lets it
# take the same locks the rest of the kernel does.
.extern _ZN7desktop6kernel17systemCallHandlerEPNS0_9TrapFrameE
start_function _ZN7desktop6kernel15systemCallEntryEv
.cfi_startproc simple
.cfi_signal_frame
    swapgs
    mov qword ptr gs:PcbUserStack, rsp
    mov rsp, qword ptr gs:PcbKernelStack
    sub rsp, SizeofTr
    and rsp, -64
.cfi_def_cfa rsp, SizeofTr
.cfi_rel_offset rsp, TrRsp
.cfi_rel_offset rip, TrRip

    # The registers first, because every one of them is live: rax carries the call number, rcx and
    # r11 the return address and flags, and the rest the arguments. Storing them is what frees rax
    # to address the frame.
    save_registers

    # The five words a gate would have pushed. The selectors are constants because there is no other
    # ring three a syscall can arrive from, and they are the two the processor will put back.
    mov rax, qword ptr gs:PcbUserStack
    mov qword ptr [rsp+TrSs], SelUserData
    mov qword ptr [rsp+TrRsp], rax
    mov qword ptr [rsp+TrRflags], r11
    mov qword ptr [rsp+TrCs], SelUserCode
    mov qword ptr [rsp+TrRip], rcx

    mov rdi, rsp
    cld
    sti
    call _ZN7desktop6kernel17systemCallHandlerEPNS0_9TrapFrameE
    cli

    # A thread that has been asked to terminate dies here, as it does on every other way out of the
    # kernel. There is no ring or null thread to test for: this path is only ever reached from ring
    # three by a thread that is running.
    mov rax, qword ptr gs:PcbCurrentThread
    cmp byte ptr [rax+ThTerminate], 0
    je 1f
    sti
    call _ZN7desktop6kernel22terminateCurrentThreadEv
1:
    # sysretq faults in ring zero, with the user stack already loaded, if the address it is given is
    # not canonical. A frame that fails the test leaves through iretq instead, which reports the
    # fault to the thread that caused it. The test comes before the registers are reloaded so that
    # rax is still scratch and the call's result is not lost on the way to the slow path.
    mov rcx, qword ptr [rsp+TrRip]
    mov rax, rcx
    shl rax, 16
    sar rax, 16
    cmp rax, rcx
    jne 2f

    restore_registers

    # sysretq takes rip from rcx and flags from r11, and restores no stack pointer, so rsp is loaded
    # here. It has to be the last thing read out of the frame.
    mov rcx, qword ptr [rsp+TrRip]
    mov r11, qword ptr [rsp+TrRflags]
    mov rsp, qword ptr [rsp+TrRsp]
    swapgs
    sysretq

2:
    restore_registers
    swapgs
    add rsp, TrRip
.cfi_def_cfa_offset SizeofTr - TrRip
    iretq
.cfi_endproc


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
    test rax, rax
    jz select_thread

    # Store non-volatile registers. These are the outgoing thread's own values -- nothing may be
    # loaded into one of them before this, or the thread is resumed with whatever was written over
    # it. They are not in the trap frame: every other handler is a C++ call that preserves them, and
    # this is the one path where the registers and the stack under them belong to different threads.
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

    # The stack has been switched, so the outgoing thread is no longer standing on its own. Only now
    # may it be given to anyone who will act on its kernel stack -- a run queue another processor
    # takes it off and resumes it from, or the reaper that frees it.
    call _ZN7desktop6kernel6Thread14completeSwitchEv

    # Restore non-volatile registers from new thread
    mov rax, qword ptr gs:PcbCurrentThread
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
