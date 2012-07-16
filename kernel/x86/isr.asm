[BITS 32]
[global isr0]
[global isr1]
[global isr3]
[global isr4]
[global isr5]
[global isr6]
[global isr7]
[global isr8]
[global isr9]
[global isr10]
[global isr11]
[global isr12]
[global isr13]
[global isr14]
[global isr16]
[global irq0]
[global irq1]
[global irq2]
[global irq3]
[global irq4]
[global irq5]
[global irq6]
[global irq7]
[global irq8]
[global irq9]
[global irq10]
[global irq11]
[global irq12]
[global irq13]
[global irq14]
[global irq15]
[global isr80]
[global isr81]
[global _ZN6Kernel10Interrupts10DefaultIsrEv]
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
[extern _ZN6Kernel9Scheduler14ScheduleThreadEPc]
[extern isr_syscall]
[extern _ZN6Kernel12ArchSpecific19m_interruptHandlersE]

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

_ZN6Kernel10Interrupts10DefaultIsrEv:
 ret

isr0:
 pushall
 call isr_divide_error
 popall

isr1:
 pushall
 call isr_debug_exceptions
 popall
 
isr3:
 pushall
 call isr_breakpoint
 popall
 
isr4:
 pushall
 call isr_overflow
 popall
 
isr5:
 pushall
 call isr_bounds_check
 popall
 
isr6:
 pushall
 call isr_invalid_opcode
 popall
 
isr7:
 pushall
 call isr_coprocessor_not_available
 popall
 
isr8:
 pushall
 call isr_double_fault
 popall

isr9:
 pushall
 call isr_coprocessor_segment_overrun
 popall
 
isr10:
 pushall
 call isr_invalid_tss
 popall
 
isr11:
 pushall
 call isr_segment_not_present
 popall
 
isr12:
 pushall
 call isr_stack_exception
 popall
 
isr13:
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
 
isr14:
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
    call PageFault
    add esp,8
    pop fs
    pop es
    pop ds
    pop edx
    pop ecx
    pop ebx
    pop eax
    iret
 
isr16:
 pushall
 call isr_coprocessor_error
 popall

[extern _ZN6Kernel9Scheduler12TimerHandlerEPc]
irq0:
 pushall
 push esp
 call _ZN6Kernel9Scheduler12TimerHandlerEPc
 mov esp, eax
 mov    eax, 0x20
 out    0x20, al
 popall

irq1:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 132
 call [eax]
 
 mov    eax, 0x20
 out    0x20, al
 popall
 
irq2:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 136
 call [eax]
 
 mov    eax, 0x20
 out    0x20, al
 popall
 
irq3:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 140
 call [eax]
 
 mov    eax, 0x20
 out    0x20, al
 popall
 
irq4:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 144
 call [eax]
 
 mov    eax, 0x20
 out    0x20, al
 popall
 
irq5:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 148
 call [eax]
 
 mov    eax, 0x20
 out    0x20, al
 popall

irq6:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 152
 call [eax]
 
 mov    eax, 0x20
 out    0x20, al
 popall
 
irq7:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 156
 call [eax]
 
 mov    eax, 0x20
 out    0x20, al
 popall
 
irq8:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 160
 call [eax]
 
 mov    eax, 0x20
 out    0xa0, al
 out    0x20, al
 popall
 
irq9:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 164
 call [eax]
 
 mov    eax, 0x20
 out    0xa0, al
 out    0x20, al
 popall
 
irq10:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 168
 call [eax]
 
 mov    eax, 0x20
 out    0xa0, al
 out    0x20, al
 popall
 
irq11:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 172
 call [eax]
 
 mov    eax, 0x20
 out    0xa0, al
 out    0x20, al
 popall
 
irq12:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 176
 call [eax]
 
 mov    eax, 0x20
 out    0xa0, al
 out    0x20, al
 popall
 
irq13:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 180
 call [eax]
 
 mov    eax, 0x20
 out    0xa0, al
 out    0x20, al
 popall
 
irq14:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 184
 call [eax]
 
 mov    eax, 0x20
 out    0xa0, al
 out    0x20, al
 popall
 
irq15:
 pushall
 mov	eax, _ZN6Kernel12ArchSpecific19m_interruptHandlersE + 188
 call [eax]
 
 mov    eax, 0x20
 out    0xa0, al
 out    0x20, al
 popall

[extern SystemCall]
isr80:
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
 call SystemCall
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
isr81:
 pushall
 push esp
 call _ZN6Kernel9Scheduler14ScheduleThreadEPc
 mov esp, eax
 popall
