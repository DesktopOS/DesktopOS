[BITS 64]

%macro start_exception 0
    sub rsp, 0x150
    and rsp, 0xfffffffffffffff0
    mov qword [rsp], rax
    mov qword [rsp+8], rcx
    mov qword [rsp+0x10], rdx
    mov qword [rsp+0x18], rsi
    mov qword [rsp+0x20], rdi
    mov qword [rsp+0x28], r8
    mov qword [rsp+0x30], r9
    mov qword [rsp+0x38], r10
    mov qword [rsp+0x40], r11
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
%endmacro

%macro end_exception 0
    mov qword rax, [rsp]
    mov qword rcx, [rsp+8]
    mov qword rdx, [rsp+0x10]
    mov qword rsi, [rsp+0x18]
    mov qword rdi, [rsp+0x20]
    mov qword r8, [rsp+0x28]
    mov qword r9, [rsp+0x30]
    mov qword r10, [rsp+0x38]
    mov qword r11, [rsp+0x40]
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
    iretq
%endmacro


[global _ZN4Muon6Kernel23AlignmentCheckExceptionEv]
_ZN4Muon6Kernel23AlignmentCheckExceptionEv:
    start_exception
    end_exception

[global _ZN4Muon6Kernel27BoundRangeExceededExceptionEv]
_ZN4Muon6Kernel27BoundRangeExceededExceptionEv:
    start_exception
    end_exception

[global _ZN4Muon6Kernel19BreakpointExceptionEv]
_ZN4Muon6Kernel19BreakpointExceptionEv:
    start_exception
bph:
    jmp bph
    end_exception

[global _ZN4Muon6Kernel14DebugExceptionEv]
_ZN4Muon6Kernel14DebugExceptionEv:
    start_exception
    end_exception

[global _ZN4Muon6Kernel27DeviceNotAvailableExceptionEv]
_ZN4Muon6Kernel27DeviceNotAvailableExceptionEv:
    start_exception
    end_exception

[global _ZN4Muon6Kernel17DisableInterruptsEv]
_ZN4Muon6Kernel17DisableInterruptsEv:
    pushfq
    pop rax
    and eax, 0x200
    shr eax, 9
    cli
    ret

[extern _ZN4Muon6Kernel18DivideErrorHandlerEPNS0_9TrapFrameE]
[global _ZN4Muon6Kernel20DivideErrorExceptionEv]
_ZN4Muon6Kernel20DivideErrorExceptionEv:
    start_exception
    call _ZN4Muon6Kernel18DivideErrorHandlerEPNS0_9TrapFrameE
    end_exception

[extern _ZN4Muon6Kernel18DoubleFaultHandlerEPNS0_9TrapFrameE]
[global _ZN4Muon6Kernel20DoubleFaultExceptionEv]
_ZN4Muon6Kernel20DoubleFaultExceptionEv:
    start_exception
    call _ZN4Muon6Kernel18DoubleFaultHandlerEPNS0_9TrapFrameE
    end_exception

[global _ZN4Muon6Kernel16EnableInterruptsEv]
_ZN4Muon6Kernel16EnableInterruptsEv:
    sti
    ret

[global _ZN4Muon6Kernel26GeneralProtectionExceptionEv]
_ZN4Muon6Kernel26GeneralProtectionExceptionEv:
    start_exception
    end_exception

[global _ZN4Muon6Kernel22InvalidOpcodeExceptionEv]
_ZN4Muon6Kernel22InvalidOpcodeExceptionEv:
    start_exception
    end_exception

[extern _ZN4Muon6Kernel17InvalidTssHandlerEPNS0_9TrapFrameE]
[global _ZN4Muon6Kernel19InvalidTssExceptionEv]
_ZN4Muon6Kernel19InvalidTssExceptionEv:
    start_exception
    call _ZN4Muon6Kernel17InvalidTssHandlerEPNS0_9TrapFrameE
    end_exception

[extern _ZN4Muon6Kernel19MachineCheckHandlerEPNS0_9TrapFrameE]
[global _ZN4Muon6Kernel21MachineCheckExceptionEv]
_ZN4Muon6Kernel21MachineCheckExceptionEv:
    start_exception
    call _ZN4Muon6Kernel19MachineCheckHandlerEPNS0_9TrapFrameE
    end_exception

[extern _ZN4Muon6Kernel10NmiHandlerEPNS0_9TrapFrameE]
[global _ZN4Muon6Kernel12NmiInterruptEv]
_ZN4Muon6Kernel12NmiInterruptEv:
    start_exception
    call _ZN4Muon6Kernel10NmiHandlerEPNS0_9TrapFrameE
    end_exception

[global _ZN4Muon6Kernel17OverflowExceptionEv]
_ZN4Muon6Kernel17OverflowExceptionEv:
    start_exception
    end_exception

[extern _ZN4Muon6Kernel16PageFaultHandlerEPNS0_9TrapFrameE]
[global _ZN4Muon6Kernel18PageFaultExceptionEv]
_ZN4Muon6Kernel18PageFaultExceptionEv:
    start_exception
    call _ZN4Muon6Kernel16PageFaultHandlerEPNS0_9TrapFrameE
    end_exception

[extern _ZN4Muon6Kernel24SegmentNotPresentHandlerEPNS0_9TrapFrameE]
[global _ZN4Muon6Kernel17SegmentNotPresentEv]
_ZN4Muon6Kernel17SegmentNotPresentEv:
    start_exception
    call _ZN4Muon6Kernel24SegmentNotPresentHandlerEPNS0_9TrapFrameE
    end_exception

[global _ZN4Muon6Kernel4Boot6SetIdtERNS1_11IdtRegisterE]
_ZN4Muon6Kernel4Boot6SetIdtERNS1_11IdtRegisterE:
    mov rax, rdi
    lidt [rax]
    ret

[global _ZN4Muon6Kernel26SimdFloatingPointExceptionEv]
_ZN4Muon6Kernel26SimdFloatingPointExceptionEv:
    start_exception
    end_exception

[global _ZN4Muon6Kernel17SpuriousInterruptEv]
_ZN4Muon6Kernel17SpuriousInterruptEv:
    iretq

[extern _ZN4Muon6Kernel17StackFaultHandlerEPNS0_9TrapFrameE]
[global _ZN4Muon6Kernel19StackFaultExceptionEv]
_ZN4Muon6Kernel19StackFaultExceptionEv:
    start_exception
    call _ZN4Muon6Kernel17StackFaultHandlerEPNS0_9TrapFrameE
    end_exception

[global _ZN4Muon6Kernel23VirtualizationExceptionEv]
_ZN4Muon6Kernel23VirtualizationExceptionEv:
    start_exception
    end_exception

[global _ZN4Muon6Kernel24X87FpuFloatingPointErrorEv]
_ZN4Muon6Kernel24X87FpuFloatingPointErrorEv:
    start_exception
    end_exception
