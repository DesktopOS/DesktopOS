[global isr]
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
[extern ScheduleNext]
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

isr:
 pusha
 push gs
 push fs
 push ds
 push es

 mov    eax, 0x20
 out    0x20, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret

isr0:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_divide_error
 
 mov    eax, 0x20
 out    0x20, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret

isr1:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_debug_exceptions
 
 mov    eax, 0x20
 out    0x20, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret
 
isr3:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_breakpoint
 
 mov    eax, 0x20
 out    0x20, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret
 
isr4:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_overflow
 
 mov    eax, 0x20
 out    0x20, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret
 
isr5:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_bounds_check
 
 mov    eax, 0x20
 out    0x20, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret
 
isr6:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_invalid_opcode
 
 mov    eax, 0x20
 out    0x20, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret
 
isr7:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_coprocessor_not_available
 
 mov    eax, 0x20
 out    0x20, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret
 
isr8:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_double_fault
 
 mov    eax, 0x20
 out    0x20, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret

isr9:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_coprocessor_segment_overrun
 
 mov    eax, 0x20
 out    0x20, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret
 
isr10:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_invalid_tss
 
 mov    eax, 0x20
 out    0x20, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret
 
isr11:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_segment_not_present
 
 mov    eax, 0x20
 out    0x20, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret
 
isr12:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_stack_exception
 
 mov    eax, 0x20
 out    0x20, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret
 
isr13:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_general_protection_exception
 
 mov    eax, 0x20
 out    0x20, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret
 
isr14:
	xchg [esp],eax
	push ecx
	push edx
	push ds
	push es
	push fs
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
	pop eax
	iret
 
isr16:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_coprocessor_error
 
 mov    eax, 0x20
 out    0x20, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret

irq0:
 pusha
 push esp
 call ScheduleNext
 mov esp, eax
 mov    eax, 0x20
 out    0x20, al

 popa
 iret
 
irq1:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_keyboard
 
 mov    eax, 0x20
 out    0x20, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret
 
irq2:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_irq2
 
 mov    eax, 0x20
 out    0x20, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret
 
irq3:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_com2
 
 mov    eax, 0x20
 out    0x20, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret
 
irq4:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_com1
 
 mov    eax, 0x20
 out    0x20, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret
 
irq5:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_lpt2
 
 mov    eax, 0x20
 out    0x20, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret

[extern FloppyDone]
irq6:
 pusha
 push gs
 push fs
 push ds
 push es

 call FloppyDone
 
 mov    eax, 0x20
 out    0x20, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret
 
irq7:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_lpt1
 
 mov    eax, 0x20
 out    0x20, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret
 
irq8:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_cmos_real_time_clock
 
 mov    eax, 0x20
 out    0x20, al
 out    0xa0, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret
 
irq9:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_irq9
 
 mov    eax, 0x20
 out    0x20, al
 out    0xa0, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret
 
irq10:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_irq10
 
 mov    eax, 0x20
 out    0x20, al
 out    0xa0, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret
 
irq11:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_irq11
 
 mov    eax, 0x20
 out    0x20, al
 out    0xa0, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret
 
irq12:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_mouse
 
 mov    eax, 0x20
 out    0x20, al
 out    0xa0, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret
 
irq13:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_numeric_coprocessor
 
 mov    eax, 0x20
 out    0x20, al
 out    0xa0, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret
 
irq14:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_hard_disk_drive
 
 mov    eax, 0x20
 out    0x20, al
 out    0xa0, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret
 
irq15:
 pusha
 push gs
 push fs
 push ds
 push es

 call isr_irq15
 
 mov    eax, 0x20
 out    0x20, al
 out    0xa0, al

 pop es
 pop ds
 pop fs
 pop gs
 popa
 iret

[extern SystemCall]
isr80:
 push ecx
 push edx
 push esi
 push edi
 push gs
 push fs
 push ds
 push es
 push ebx
 push eax

 call SystemCall
 add esp, 8

 pop es
 pop ds
 pop fs
 pop gs
 pop edi
 pop esi
 pop edx
 pop ecx
 iret
