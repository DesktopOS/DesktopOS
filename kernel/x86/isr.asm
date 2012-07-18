[BITS 32]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers10DefaultIsrEv]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq0Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq1Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq2Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq3Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq4Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq5Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq6Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq7Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq8Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Irq9Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Irq10Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Irq11Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Irq12Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Irq13Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Irq14Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Irq15Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Isr0Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Isr1Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Isr2Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Isr3Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Isr4Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Isr5Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Isr6Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Isr7Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Isr8Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers4Isr9Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr10Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr11Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr12Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr13Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr14Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr16Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr17Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr18Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr19Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr80Ev]
[global _ZN6Kernel12ArchSpecific17InterruptHandlers5Isr81Ev]
[global _ZN6Kernel10Interrupts10DefaultIsrEv]

[extern _ZN6Kernel9Scheduler14ScheduleThreadEPc]
[extern _ZN6Kernel12ArchSpecific19m_interruptHandlersE]

[extern isr_divide_error]
[extern isr_debug_exceptions]
[extern isr_breakpoint]
[extern isr_overflow]
[extern isr_bounds_check]
[extern isr_invalid_opcode]
[extern isr_coprocessor_not_available]
[extern isr_double_fault]
[extern isr_coprocessor_segment_overrun]
[extern isr_invalid_tss]
[extern isr_segment_not_present]
[extern isr_stack_exception]
[extern isr_general_protection_exception]
[extern PageFault]
[extern isr_coprocessor_error]
[extern isr_syscall]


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

_ZN6Kernel12ArchSpecific17InterruptHandlers10DefaultIsrEv:
 ret

_ZN6Kernel12ArchSpecific17InterruptHandlers4Isr0Ev:
 pushall
 call isr_divide_error
 popall

_ZN6Kernel12ArchSpecific17InterruptHandlers4Isr1Ev:
 pushall
 call isr_debug_exceptions
 popall

_ZN6Kernel12ArchSpecific17InterruptHandlers4Isr2Ev:
 pushall
 ;call isr_nmi
 popall
 
_ZN6Kernel12ArchSpecific17InterruptHandlers4Isr3Ev:
 pushall
 call isr_breakpoint
 popall
 
_ZN6Kernel12ArchSpecific17InterruptHandlers4Isr4Ev:
 pushall
 call isr_overflow
 popall
 
_ZN6Kernel12ArchSpecific17InterruptHandlers4Isr5Ev:
 pushall
 call isr_bounds_check
 popall
 
_ZN6Kernel12ArchSpecific17InterruptHandlers4Isr6Ev:
 pushall
 call isr_invalid_opcode
 popall
 
_ZN6Kernel12ArchSpecific17InterruptHandlers4Isr7Ev:
 pushall
 call isr_coprocessor_not_available
 popall
 
_ZN6Kernel12ArchSpecific17InterruptHandlers4Isr8Ev:
 pushall
 call isr_double_fault
 popall

_ZN6Kernel12ArchSpecific17InterruptHandlers4Isr9Ev:
 pushall
 call isr_coprocessor_segment_overrun
 popall
 
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr10Ev:
 pushall
 call isr_invalid_tss
 popall
 
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr11Ev:
 pushall
 call isr_segment_not_present
 popall
 
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr12Ev:
 pushall
 call isr_stack_exception
 popall
 
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr13Ev:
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
    push eax
    call isr_general_protection_exception
    add esp,8
    pop fs
    pop es
    pop ds
    pop edx
    pop ecx
    pop ebx
    pop eax
    iret
 
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr14Ev:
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
    ;call PageFault
    add esp,8
    pop fs
    pop es
    pop ds
    pop edx
    pop ecx
    pop ebx
    pop eax
    iret
 
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr16Ev:
 pushall
 call isr_coprocessor_error
 popall

_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr17Ev:
 pushall
 call isr_invalid_tss
 popall

_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr18Ev:
 pushall
 call isr_invalid_tss
 popall

_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr19Ev:
 pushall
 call isr_invalid_tss
 popall

[extern _ZN6Kernel9Scheduler12TimerHandlerEPc]
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq0Ev:
 pushall
 push esp
 call _ZN6Kernel9Scheduler12TimerHandlerEPc
 mov esp, eax
 mov    eax, 0x20
 out    0x20, al
 popall

_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq1Ev:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 132
 call [eax]
 
 mov    eax, 0x20
 out    0x20, al
 popall
 
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq2Ev:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 136
 call [eax]
 
 mov    eax, 0x20
 out    0x20, al
 popall
 
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq3Ev:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 140
 call [eax]
 
 mov    eax, 0x20
 out    0x20, al
 popall
 
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq4Ev:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 144
 call [eax]
 
 mov    eax, 0x20
 out    0x20, al
 popall
 
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq5Ev:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 148
 call [eax]
 
 mov    eax, 0x20
 out    0x20, al
 popall

_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq6Ev:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 152
 call [eax]
 
 mov    eax, 0x20
 out    0x20, al
 popall
 
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq7Ev:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 156
 call [eax]
 
 mov    eax, 0x20
 out    0x20, al
 popall
 
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq8Ev:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 160
 call [eax]
 
 mov    eax, 0x20
 out    0xa0, al
 out    0x20, al
 popall
 
_ZN6Kernel12ArchSpecific17InterruptHandlers4Irq9Ev:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 164
 call [eax]
 
 mov    eax, 0x20
 out    0xa0, al
 out    0x20, al
 popall
 
_ZN6Kernel12ArchSpecific17InterruptHandlers5Irq10Ev:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 168
 call [eax]
 
 mov    eax, 0x20
 out    0xa0, al
 out    0x20, al
 popall
 
_ZN6Kernel12ArchSpecific17InterruptHandlers5Irq11Ev:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 172
 call [eax]
 
 mov    eax, 0x20
 out    0xa0, al
 out    0x20, al
 popall
 
_ZN6Kernel12ArchSpecific17InterruptHandlers5Irq12Ev:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 176
 call [eax]
 
 mov    eax, 0x20
 out    0xa0, al
 out    0x20, al
 popall
 
_ZN6Kernel12ArchSpecific17InterruptHandlers5Irq13Ev:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 180
 call [eax]
 
 mov    eax, 0x20
 out    0xa0, al
 out    0x20, al
 popall
 
_ZN6Kernel12ArchSpecific17InterruptHandlers5Irq14Ev:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 184
 call [eax]
 
 mov    eax, 0x20
 out    0xa0, al
 out    0x20, al
 popall
 
_ZN6Kernel12ArchSpecific17InterruptHandlers5Irq15Ev:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 188
 call [eax]
 
 mov    eax, 0x20
 out    0xa0, al
 out    0x20, al
 popall

[extern SystemCall]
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
 ;call SystemCall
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

[extern _ZN6Kernel9Scheduler14ScheduleThreadEPc]
_ZN6Kernel12ArchSpecific17InterruptHandlers5Isr81Ev:
 pushall
 push esp
 call _ZN6Kernel9Scheduler14ScheduleThreadEPc
 mov esp, eax
 popall
