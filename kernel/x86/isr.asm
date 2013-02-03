[BITS 32]

%macro pushall 0
    pusha
    push gs
    push fs
    push es
    push ds
    mov ecx, 16
    mov ds, cx
    mov es, cx
    mov fs, cx
    mov gs, cx    
%endmacro

%macro popall 0
    pop ds
    pop es
    pop fs
    pop gs
    popa
    iret
%endmacro


[global _ZN6Kernel12ArchSpecific17InterruptHandlers10DefaultIsrEv]
_ZN6Kernel12ArchSpecific17InterruptHandlers10DefaultIsrEv:
    ret

[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq0Ev]
[extern _ZN6Kernel9Scheduler12TimerHandlerEPc]
[extern _ZN6Kernel10Interrupts14m_disableCountE]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq0Ev:
    pushall
    push esp
    inc dword [_ZN6Kernel10Interrupts14m_disableCountE]
    call _ZN6Kernel9Scheduler12TimerHandlerEPc
    mov esp, eax
    mov eax, 0x20
    out 0x20, al
    pop ds
    pop es
    pop fs
    pop gs
    popa
    call _ZN6Kernel10Interrupts6EnableEv
    iret

[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq1Ev]
[extern _ZN6Kernel12ArchSpecific19m_interruptHandlersE]
[extern _ZN6Kernel12ArchSpecific18m_interruptContextE]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq1Ev:
    pushall
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 132
    push dword [_ZN6Kernel12ArchSpecific18m_interruptContextE + 132]
    call [eax]
    add esp, 4
    mov eax, 0x20
    out 0x20, al
    popall
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq2Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq2Ev:
    pushall
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 136
    push dword [_ZN6Kernel12ArchSpecific18m_interruptContextE + 136]
    call [eax]
    add esp, 4
    mov eax, 0x20
    out 0x20, al
    popall
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq3Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq3Ev:
    pushall
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 140
    push dword [_ZN6Kernel12ArchSpecific18m_interruptContextE + 140]
    call [eax]
    add esp, 4
    mov eax, 0x20
    out 0x20, al
    popall
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq4Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq4Ev:
    pushall
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 144
    call [eax]
    mov eax, 0x20
    out 0x20, al
    popall
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq5Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq5Ev:
    pushall
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 148
    call [eax]
    mov eax, 0x20
    out 0x20, al
    popall

[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq6Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq6Ev:
    pushall
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 152
    call [eax]
    mov eax, 0x20
    out 0x20, al
    popall
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq7Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq7Ev:
    pushall
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 156
    call [eax]
    mov eax, 0x20
    out 0x20, al
    popall
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq8Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq8Ev:
    pushall
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 160
    call [eax]
    mov eax, 0x20
    out 0xa0, al
    out 0x20, al
    popall
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq9Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq9Ev:
    pushall
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 164
    push dword [_ZN6Kernel12ArchSpecific18m_interruptContextE + 164]
    call [eax]
    add esp, 4
    mov eax, 0x20
    out 0xa0, al
    out 0x20, al
    popall
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Irq10Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers5Irq10Ev:
    pushall
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 168
    call [eax]
    mov eax, 0x20
    out 0xa0, al
    out 0x20, al
    popall
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Irq11Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers5Irq11Ev:
    pushall
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 172
    call [eax]
    mov eax, 0x20
    out 0xa0, al
    out 0x20, al
    popall
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Irq12Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers5Irq12Ev:
    pushall
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 176
    call [eax]
    mov eax, 0x20
    out 0xa0, al
    out 0x20, al
    popall
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Irq13Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers5Irq13Ev:
    pushall
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 180
    call [eax]
    mov eax, 0x20
    out 0xa0, al
    out 0x20, al
    popall
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Irq14Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers5Irq14Ev:
    pushall
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 184
    call [eax]
    mov eax, 0x20
    out 0xa0, al
    out 0x20, al
    popall
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Irq15Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers5Irq15Ev:
 pushall
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 188
    call [eax]
    mov eax, 0x20
    out 0xa0, al
    out 0x20, al
    popall

[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Isr0Ev]
[extern _ZN6Kernel17ExceptionHandlers12DivideByZeroEv]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Isr0Ev:
    pushall
    call _ZN6Kernel17ExceptionHandlers12DivideByZeroEv
    popall

[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Isr2Ev]
[extern _ZN6Kernel17ExceptionHandlers5FatalEv]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Isr2Ev:
    pushall
    call _ZN6Kernel17ExceptionHandlers5FatalEv
    popall

[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Isr3Ev]
[extern _ZN6Kernel17ExceptionHandlers10BreakpointEv]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Isr3Ev:
    pushall
    call _ZN6Kernel17ExceptionHandlers10BreakpointEv
    popall
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Isr4Ev]
[extern _ZN6Kernel17ExceptionHandlers16InvalidOperationEv]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Isr4Ev:
    pushall
    call _ZN6Kernel17ExceptionHandlers16InvalidOperationEv
    popall
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Isr5Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Isr5Ev:
    pushall
    call _ZN6Kernel17ExceptionHandlers16InvalidOperationEv
    popall
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Isr6Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Isr6Ev:
    pushall
    call _ZN6Kernel17ExceptionHandlers16InvalidOperationEv
    popall
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Isr7Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Isr7Ev:
    pushall
    call _ZN6Kernel17ExceptionHandlers16InvalidOperationEv
    popall
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Isr8Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Isr8Ev:
    pushall
    call _ZN6Kernel17ExceptionHandlers5FatalEv
    popall

[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr10Ev] 
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr10Ev:
    pushall
    call _ZN6Kernel17ExceptionHandlers5FatalEv
    popall
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr11Ev] 
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr11Ev:
    pushall
    call _ZN6Kernel17ExceptionHandlers16InvalidOperationEv
    popall
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr12Ev] 
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr12Ev:
    pushall
    call _ZN6Kernel17ExceptionHandlers16InvalidOperationEv
    popall
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr13Ev] 
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr13Ev:
    pushall
    call _ZN6Kernel17ExceptionHandlers16InvalidOperationEv
    popall
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr14Ev] 
[extern _ZN6Kernel6Memory9PageFaultEjPv]
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr14Ev:
    push ebp
    mov ebp, esp
    sub esp, 4
    xchg [esp],eax
    push ecx
    push ebx
    push edx
    push ds
    push es
    push fs
    mov ecx, 16
    mov ds, cx
    mov es, cx
    mov fs, cx
    mov gs, cx
    mov edx,cr2
    push edx
    push eax
    call _ZN6Kernel6Memory9PageFaultEjPv
    add esp, 8
    pop fs
    pop es
    pop ds
    pop edx
    pop ecx
    pop ebx
    pop eax
    add esp, 4
    leave
    iret
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr16Ev] 
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr16Ev:
    pushall
    call _ZN6Kernel17ExceptionHandlers16InvalidOperationEv
    popall

[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr17Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr17Ev:
    pushall
    call _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr17Ev
    popall

[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr18Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr18Ev:
    pushall
    call _ZN6Kernel17ExceptionHandlers5FatalEv
    popall

[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr19Ev]
[extern _ZN6Kernel12ArchSpecific17InterruptHandlers22FloatingPointExceptionEv]
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr19Ev:
    pushall
    call _ZN6Kernel12ArchSpecific17InterruptHandlers22FloatingPointExceptionEv
    popall

[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr80Ev]
[extern _ZN6Kernel11SystemCalls7HandlerEiPv]
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr80Ev:
    push ds
    push es
    push fs
    push gs
    push edi
    push esi
    push ebp
    push ebx
    push ecx
    push edx
    push eax
    mov ecx, 16
    mov ds, cx
    mov es, cx
    mov fs, cx
    mov gs, cx
    call _ZN6Kernel11SystemCalls7HandlerEiPv
    add esp, 8
    pop ecx
    pop ebx
    pop ebp
    pop esi
    pop edi
    pop gs
    pop fs
    pop es
    pop ds
    iret

[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr81Ev]
[extern _ZN6Kernel9Scheduler14ScheduleThreadEPc]
[extern _ZN6Kernel10Interrupts6EnableEv]
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr81Ev:
    pushall
    push esp
    inc dword [_ZN6Kernel10Interrupts14m_disableCountE]
    call _ZN6Kernel9Scheduler14ScheduleThreadEPc
    mov esp, eax
    pop ds
    pop es
    pop fs
    pop gs
    popa
    call _ZN6Kernel10Interrupts6EnableEv
    iret