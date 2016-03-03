.intel_syntax noprefix

#define NvRbx 0
#define NvRbp 8
#define NvR12 0x10
#define NvR13 0x18
#define NvR14 0x20
#define NvR15 0x28

#define PcbCurrentThread 0x10

#define ThContext 0x80
#define ThFunction 0x88
#define ThKernelStackPointer 0xa0
#define ThNvContext 0xa8
#define ThReturnCode 0xd4

#define TrPreviousIrql 0x150


.macro start_exception
.cfi_startproc simple
.cfi_signal_frame
    sub rsp, 0x150
    and rsp, 0xfffffffffffffff0
.cfi_def_cfa rsp, 0x180
.cfi_rel_offset rsp, 0x170
.cfi_rel_offset rip, 0x158
    mov qword ptr [rsp], rax
.cfi_rel_offset rax, 0
    mov qword ptr [rsp+8], rcx
.cfi_rel_offset rcx, 8
    mov qword ptr [rsp+0x10], rdx
.cfi_rel_offset rdx, 0x10
    mov qword ptr [rsp+0x18], rsi
.cfi_rel_offset rsi, 0x18
    mov qword ptr [rsp+0x20], rdi
.cfi_rel_offset rdi, 0x20
    mov qword ptr [rsp+0x28], r8
.cfi_rel_offset r8, 0x28
    mov qword ptr [rsp+0x30], r9
.cfi_rel_offset r9, 0x30
    mov qword ptr [rsp+0x38], r10
.cfi_rel_offset r10, 0x38
    mov qword ptr [rsp+0x40], r11
.cfi_rel_offset r11, 0x40
    movaps [rsp+0x50], xmm0
    movaps [rsp+0x60], xmm1
    movaps [rsp+0x70], xmm2
    movaps [rsp+0x80], xmm3
    movaps [rsp+0x90], xmm4
    movaps [rsp+0xa0], xmm5
    movaps [rsp+0xb0], xmm6
    movaps [rsp+0xc0], xmm7
    movaps [rsp+0xd0], xmm8
    movaps [rsp+0xe0], xmm9
    movaps [rsp+0xf0], xmm10
    movaps [rsp+0x100], xmm11
    movaps [rsp+0x110], xmm12
    movaps [rsp+0x120], xmm13
    movaps [rsp+0x130], xmm14
    movaps [rsp+0x140], xmm15
    mov rdi, rsp
    cld
.endm


.macro end_exception
    mov rax, qword ptr [rsp]
    mov rcx, qword ptr [rsp+8]
    mov rdx, qword ptr [rsp+0x10]
    mov rsi, qword ptr [rsp+0x18]
    mov rdi, qword ptr [rsp+0x20]
    mov r8, qword ptr [rsp+0x28]
    mov r9, qword ptr [rsp+0x30]
    mov r10, qword ptr [rsp+0x38]
    mov r11, qword ptr [rsp+0x40]
    movaps xmm0, [rsp+0x50]
    movaps xmm1, [rsp+0x60]
    movaps xmm2, [rsp+0x70]
    movaps xmm3, [rsp+0x80]
    movaps xmm4, [rsp+0x90]
    movaps xmm5, [rsp+0xa0]
    movaps xmm6, [rsp+0xb0]
    movaps xmm7, [rsp+0xc0]
    movaps xmm8, [rsp+0xd0]
    movaps xmm9, [rsp+0xe0]
    movaps xmm10, [rsp+0xf0]
    movaps xmm11, [rsp+0x100]
    movaps xmm12, [rsp+0x110]
    movaps xmm13, [rsp+0x120]
    movaps xmm14, [rsp+0x130]
    movaps xmm15, [rsp+0x140]
    add rsp, 0x158
 .cfi_def_cfa_offset 0x28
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
start_function _ZN4Muon6Kernel11Exception ## num ## Ev; \
    start_exception; \
    call handler; \
    end_exception


#define define_interrupt(num, handler) \
.extern handler; \
start_function _ZN4Muon6Kernel11Interrupt ## num ## Ev; \
    start_exception; \
    mov rax, cr8; \
    mov qword ptr [rsp+TrPreviousIrql], rax; \
    mov eax, 0x ## num ## ; \
    shr eax, 4; \
    mov cr8, rax; \
    sti; \
    call handler; \
    cli; \
    mov rax, qword ptr [rsp+TrPreviousIrql] ; \
    mov cr8, rax; \
    lea rax, _ZN4Muon6Kernel8ApicBaseE; \
    mov rdx, qword ptr [rax]; \
    mov dword ptr [rdx+0xb0], 0; \
    end_exception


define_exception(00, _ZN4Muon6Kernel18DivideErrorHandlerEPNS0_9TrapFrameE)
define_exception(01, _ZN4Muon6Kernel12DebugHandlerEPNS0_9TrapFrameE)
define_exception(02, _ZN4Muon6Kernel10NmiHandlerEPNS0_9TrapFrameE)
define_exception(03, _ZN4Muon6Kernel17BreakpointHandlerEPNS0_9TrapFrameE)
define_exception(04, _ZN4Muon6Kernel15OverflowHandlerEPNS0_9TrapFrameE)
define_exception(05, _ZN4Muon6Kernel25BoundRangeExceededHandlerEPNS0_9TrapFrameE)
define_exception(06, _ZN4Muon6Kernel20InvalidOpcodeHandlerEPNS0_9TrapFrameE)
define_exception(07, _ZN4Muon6Kernel25DeviceNotAvailableHandlerEPNS0_9TrapFrameE)
define_exception(08, _ZN4Muon6Kernel18DoubleFaultHandlerEPNS0_9TrapFrameE)
define_exception(0a, _ZN4Muon6Kernel17InvalidTssHandlerEPNS0_9TrapFrameE)
define_exception(0b, _ZN4Muon6Kernel24SegmentNotPresentHandlerEPNS0_9TrapFrameE)
define_exception(0c, _ZN4Muon6Kernel17StackFaultHandlerEPNS0_9TrapFrameE)
define_exception(0d, _ZN4Muon6Kernel24GeneralProtectionHandlerEPNS0_9TrapFrameE)
define_exception(0e, _ZN4Muon6Kernel16PageFaultHandlerEPNS0_9TrapFrameE)
define_exception(11, _ZN4Muon6Kernel21AlignmentCheckHandlerEPNS0_9TrapFrameE)
define_exception(12, _ZN4Muon6Kernel19MachineCheckHandlerEPNS0_9TrapFrameE)
define_interrupt(20, _ZN4Muon6Kernel3Dpc7HandlerEPNS0_9TrapFrameE)
define_interrupt(d0, _ZN4Muon6Kernel12TimerHandlerEPNS0_9TrapFrameE)


start_function _ZN4Muon6Kernel17KernelThreadStartEv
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
    call _ZN4Muon6Kernel6Thread9TerminateEv
.cfi_endproc


start_function _ZN4Muon6Kernel18SchedulerInterruptEv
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
    call _ZN4Muon6Kernel6Thread12SelectThreadEv

    # Current thread is now the new thread to run
    mov rax, qword ptr gs:PcbCurrentThread

    # Restore rsp from new thread
    mov rsp, qword ptr [rax+ThKernelStackPointer]

    # Restore non-volatile registers from new thread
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
    lea rax, _ZN4Muon6Kernel8ApicBaseE
    mov rdx, qword ptr [rax]
    mov dword ptr [rdx+0xb0], 0
    end_exception


.global _ZN4Muon6Kernel26SimdFloatingPointExceptionEv
_ZN4Muon6Kernel26SimdFloatingPointExceptionEv:
    start_exception
    end_exception

.global _ZN4Muon6Kernel17SpuriousInterruptEv
_ZN4Muon6Kernel17SpuriousInterruptEv:
    iretq

.global _ZN4Muon6Kernel23VirtualizationExceptionEv
_ZN4Muon6Kernel23VirtualizationExceptionEv:
    start_exception
    end_exception

.global _ZN4Muon6Kernel24X87FpuFloatingPointErrorEv
_ZN4Muon6Kernel24X87FpuFloatingPointErrorEv:
    start_exception
    end_exception
