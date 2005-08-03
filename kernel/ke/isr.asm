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
[extern ScheduleThread]
[extern TimerHandler]
[extern isr_keyboard]
[extern isr_irq2]
[extern isr_com2]
[extern isr_com1]
[extern isr_lpt2]
[extern isr_floppy_disk_drive]
[extern isr_lpt1]
[extern isr_cmos_real_time_clock]
[extern isr_irq9]
[extern isr_irq10]
[extern isr_irq11]
[extern isr_mouse]
[extern isr_numeric_coprocessor]
[extern isr_hard_disk_drive]
[extern isr_irq15]
[extern isr_syscall]
[extern keInterrupts]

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

[global isr]
isr:
 pushall
 mov    eax, 0x20
 out    0x20, al
 out    0xa0, al
 popall

isr0:
 pushall
 call isr_divide_error
 mov    eax, 0x20
 out    0x20, al
 popall

isr1:
 pushall
 call isr_debug_exceptions
 mov    eax, 0x20
 out    0x20, al
 popall
 
isr3:
 pushall
 call isr_breakpoint
 
 mov    eax, 0x20
 out    0x20, al
 popall
 
isr4:
 pushall
 call isr_overflow
 
 mov    eax, 0x20
 out    0x20, al
 popall
 
isr5:
 pushall
 call isr_bounds_check
 
 mov    eax, 0x20
 out    0x20, al
 popall
 
isr6:
 pushall
 call isr_invalid_opcode
 
 mov    eax, 0x20
 out    0x20, al
 popall
 
isr7:
 pushall
 call isr_coprocessor_not_available
 
 mov    eax, 0x20
 out    0x20, al
 popall
 
isr8:
 pushall
 call isr_double_fault
 
 mov    eax, 0x20
 out    0x20, al
 popall

isr9:
 pushall
 call isr_coprocessor_segment_overrun
 
 mov    eax, 0x20
 out    0x20, al
 popall
 
isr10:
 pushall
 call isr_invalid_tss
 
 mov    eax, 0x20
 out    0x20, al
 popall
 
isr11:
 pushall
 call isr_segment_not_present
 
 mov    eax, 0x20
 out    0x20, al
 popall
 
isr12:
 pushall
 call isr_stack_exception
 
 mov    eax, 0x20
 out    0x20, al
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
 
 mov    eax, 0x20
 out    0x20, al
 popall

irq0:
 pushall
 push esp
 call TimerHandler
 mov esp, eax
 mov    eax, 0x20
 out    0x20, al
 popall

irq1:
 pushall
 mov	eax, keInterrupts + 132
 call eax
 
 mov    eax, 0x20
 out    0x20, al
 out    0xa0, al
 popall
 
irq2:
 pushall
 call isr_irq2
 
 mov    eax, 0x20
 out    0x20, al
 popall
 
irq3:
 pushall
 call isr_com2
 
 mov    eax, 0x20
 out    0x20, al
 popall
 
irq4:
 pushall
 call isr_com1
 
 mov    eax, 0x20
 out    0x20, al
 popall
 
irq5:
 pushall
 call isr_lpt2
 
 mov    eax, 0x20
 out    0x20, al
 popall

[extern FloppyDone]
irq6:
 pushall
 call FloppyDone
 
 mov    eax, 0x20
 out    0x20, al
 popall
 
irq7:
 pushall
 call isr_lpt1
 
 mov    eax, 0x20
 out    0x20, al
 popall
 
irq8:
 pushall
 call isr_cmos_real_time_clock
 
 mov    eax, 0x20
 out    0x20, al
 out    0xa0, al
 popall
 
irq9:
 pushall
 call isr_irq9
 
 mov    eax, 0x20
 out    0x20, al
 out    0xa0, al
 popall
 
irq10:
 pushall
 call isr_irq10
 
 mov    eax, 0x20
 out    0x20, al
 out    0xa0, al
 popall
 
irq11:
 pushall
 call isr_irq11
 
 mov    eax, 0x20
 out    0x20, al
 out    0xa0, al
 popall
 
irq12:
 pushall
 call isr_mouse
 
 mov    eax, 0x20
 out    0x20, al
 out    0xa0, al
 popall
 
irq13:
 pushall
 call isr_numeric_coprocessor
 
 mov    eax, 0x20
 out    0x20, al
 out    0xa0, al
 popall
 
irq14:
 pushall
 call isr_hard_disk_drive
 
 mov    eax, 0x20
 out    0x20, al
 out    0xa0, al
 popall
 
irq15:
 pushall
 call isr_irq15
 
 mov    eax, 0x20
 out    0x20, al
 out    0xa0, al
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
 sti
 call SystemCall
 cli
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

isr81:
 pushall
 push esp
 call ScheduleThread
 mov esp, eax
 popall
 