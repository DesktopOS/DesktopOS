[BITS 32]

%macro prologue 0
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

%macro epilogue 0
    pop ds
    pop es
    pop fs
    pop gs
    popa
    iret
%endmacro

%macro EOI_master 0
    mov eax, 0x20
    out 0x20, al
%endmacro

%macro EOI_both 0
    mov eax, 0x20
    out 0xa0, al
    out 0x20, al
%endmacro


[global _ZN6Kernel12ArchSpecific17InterruptHandlers10DefaultIsrEv]
_ZN6Kernel12ArchSpecific17InterruptHandlers10DefaultIsrEv:
    iret

[global _ZN6Kernel12ArchSpecific17InterruptHandlers14DefaultHandlerEv]
_ZN6Kernel12ArchSpecific17InterruptHandlers14DefaultHandlerEv:
    ret

[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq0Ev]
[extern _ZN6Kernel9Scheduler12TimerHandlerEPc]
[extern _ZN6Kernel10Interrupts14m_disableCountE]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq0Ev:
    prologue
    push esp
    inc dword [_ZN6Kernel10Interrupts14m_disableCountE]
    call _ZN6Kernel9Scheduler12TimerHandlerEPc
    mov esp, eax
    call _ZN6Kernel10Interrupts6EnableEv
    EOI_master
    epilogue

[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq1Ev]
[extern _ZN6Kernel12ArchSpecific19m_interruptHandlersE]
[extern _ZN6Kernel12ArchSpecific18m_interruptContextE]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq1Ev:
    prologue
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 132
    push dword [_ZN6Kernel12ArchSpecific18m_interruptContextE + 132]
    call [eax]
    add esp, 4
    EOI_master
    epilogue
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq2Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq2Ev:
    prologue
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 136
    push dword [_ZN6Kernel12ArchSpecific18m_interruptContextE + 136]
    call [eax]
    add esp, 4
    EOI_master
    epilogue
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq3Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq3Ev:
    prologue
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 140
    push dword [_ZN6Kernel12ArchSpecific18m_interruptContextE + 140]
    call [eax]
    add esp, 4
    EOI_master
    epilogue
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq4Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq4Ev:
    prologue
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 144
    call [eax]
    EOI_master
    epilogue
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq5Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq5Ev:
    prologue
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 148
    call [eax]
    EOI_master
    epilogue

[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq6Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq6Ev:
    prologue
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 152
    call [eax]
    EOI_master
    epilogue
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq7Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq7Ev:
    prologue
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 156
    call [eax]
    EOI_master
    epilogue
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq8Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq8Ev:
    prologue
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 160
    call [eax]
    EOI_both
    epilogue
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq9Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq9Ev:
    prologue
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 164
    push dword [_ZN6Kernel12ArchSpecific18m_interruptContextE + 164]
    call [eax]
    add esp, 4
    EOI_both
    epilogue
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Irq10Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers5Irq10Ev:
    prologue
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 168
    call [eax]
    EOI_both
    epilogue
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Irq11Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers5Irq11Ev:
    prologue
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 172
    call [eax]
    EOI_both
    epilogue
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Irq12Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers5Irq12Ev:
    prologue
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 176
    call [eax]
    EOI_both
    epilogue
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Irq13Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers5Irq13Ev:
    prologue
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 180
    call [eax]
    EOI_both
    epilogue
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Irq14Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers5Irq14Ev:
    prologue
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 184
    call [eax]
    EOI_both
    epilogue
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Irq15Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers5Irq15Ev:
 prologue
    mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 188
    call [eax]
    EOI_both
    epilogue

[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Isr0Ev]
[extern _ZN6Kernel17ExceptionHandlers12DivideByZeroEv]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Isr0Ev:
    prologue
    call _ZN6Kernel17ExceptionHandlers12DivideByZeroEv
    epilogue

[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Isr2Ev]
[extern _ZN6Kernel17ExceptionHandlers5FatalEv]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Isr2Ev:
    prologue
    call _ZN6Kernel17ExceptionHandlers5FatalEv
    epilogue

[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Isr3Ev]
[extern _ZN6Kernel17ExceptionHandlers10BreakpointEv]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Isr3Ev:
    prologue
    call _ZN6Kernel17ExceptionHandlers10BreakpointEv
    epilogue
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Isr4Ev]
[extern _ZN6Kernel17ExceptionHandlers16InvalidOperationEv]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Isr4Ev:
    prologue
    call _ZN6Kernel17ExceptionHandlers16InvalidOperationEv
    epilogue
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Isr5Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Isr5Ev:
    prologue
    call _ZN6Kernel17ExceptionHandlers16InvalidOperationEv
    epilogue
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Isr6Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Isr6Ev:
    prologue
    call _ZN6Kernel17ExceptionHandlers16InvalidOperationEv
    epilogue
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Isr7Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Isr7Ev:
    prologue
    call _ZN6Kernel17ExceptionHandlers16InvalidOperationEv
    epilogue
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Isr8Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Isr8Ev:
    prologue
    call _ZN6Kernel17ExceptionHandlers5FatalEv
    epilogue

[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr10Ev] 
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr10Ev:
    prologue
    call _ZN6Kernel17ExceptionHandlers5FatalEv
    epilogue
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr11Ev] 
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr11Ev:
    prologue
    call _ZN6Kernel17ExceptionHandlers16InvalidOperationEv
    epilogue
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr12Ev] 
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr12Ev:
    prologue
    call _ZN6Kernel17ExceptionHandlers16InvalidOperationEv
    epilogue
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr13Ev] 
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr13Ev:
    prologue
    call _ZN6Kernel17ExceptionHandlers16InvalidOperationEv
    epilogue
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr14Ev] 
[extern _ZN6Kernel6Memory9PageFaultEjPv]
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr14Ev:
    xchg [esp],eax
    prologue
    mov edx,cr2
    push edx
    push eax
    call _ZN6Kernel6Memory9PageFaultEjPv
    add esp, 8
    epilogue
    pop eax
    iret
 
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr16Ev] 
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr16Ev:
    prologue
    call _ZN6Kernel17ExceptionHandlers16InvalidOperationEv
    epilogue

[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr17Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr17Ev:
    prologue
    call _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr17Ev
    epilogue

[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr18Ev]
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr18Ev:
    prologue
    call _ZN6Kernel17ExceptionHandlers5FatalEv
    epilogue

[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr19Ev]
[extern _ZN6Kernel12ArchSpecific17InterruptHandlers22FloatingPointExceptionEv]
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr19Ev:
    prologue
    call _ZN6Kernel12ArchSpecific17InterruptHandlers22FloatingPointExceptionEv
    epilogue

[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr80Ev]
[extern _ZN6Kernel11SystemCalls7HandlerEiPv]
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr80Ev:
    prologue
    call _ZN6Kernel11SystemCalls7HandlerEiPv
    epilogue

[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr81Ev]
[extern _ZN6Kernel9Scheduler14ScheduleThreadEPc]
[extern _ZN6Kernel10Interrupts6EnableEv]
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr81Ev:
    prologue
    push esp
    inc dword [_ZN6Kernel10Interrupts14m_disableCountE]
    call _ZN6Kernel9Scheduler14ScheduleThreadEPc
    mov esp, eax
    call _ZN6Kernel10Interrupts6EnableEv
    epilogue