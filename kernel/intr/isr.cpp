/****************************************
* Desktop Operating System
* Version 1.0 Pre-alpha
* Copyright (C) 1996-2003 Andrew Harper
* 
* Interrupt Service Request Handler
* Desktop Core Component
****************************************/

#include "intr.h"
#include "debug.h"
#include "io.h"
#include "mm.h"
#include <rtl.h>
using namespace Kernel::Memory;
using namespace Kernel;

IO io;

extern "C" void isr_divide_error()
{
	KePanic("Divide by zero");
}

extern "C" void isr_debug_exceptions()
{
	return;
}

extern "C" void isr_breakpoint()
{
	return;
}

extern "C" void isr_overflow()
{
	KePanic("Overflow");
}

extern "C" void isr_bounds_check()
{
	KePanic("Bounds check");
}

extern "C" void isr_invalid_opcode()
{
	KePanic("Invalid opcode");
}

extern "C" void isr_coprocessor_not_available()
{
	return;
}

extern "C" void isr_double_fault()
{
	KePanic("Double fault");
}

extern "C" void isr_coprocessor_segment_overrun()
{
	KePanic("Coprocessor segment overrun");
}

extern "C" void isr_invalid_tss()
{
	KePanic("Invalid TSS");
}

extern "C" void isr_segment_not_present()
{
	KePanic("Segment not present");
}

extern "C" void isr_stack_exception()
{
	KePanic("Stack exception");
}

extern "C" void isr_general_protection_exception()
{
	KePanic("General protection exception");
}

extern "C" void isr_page_fault()
{
	unsigned long* address = read_cr2();
	PageDirectory pageDir(read_cr3());
	//KePanic(RtlUnsignedIntegerToString((unsigned long)address,16));
	if (1)
	{
		PageTable pageTable(MmAllocatePage());
		pageTable.SetEntry((unsigned long*)address, MmAllocatePage());
		KePanic("!");
		pageDir.SetPageTable(address, pageTable.GetAddress());
	}
	else
	{
		KePanic("Pagedir != 0");
		PageTable pageTable((unsigned long*)pageDir.GetPageTable(address));
		pageTable.SetEntry((unsigned long*)address, MmAllocatePage());
	}
}

extern "C" void isr_coprocessor_error()
{
	KePanic("Coprocessor error");
}

extern "C" void isr_system_timer()
{
	static int count = 0;
	Console* console = Console::CurrentConsole;
	console->WriteLine(RtlUnsignedIntegerToString(count++));
}

extern "C" void isr_keyboard()
{
	io.ReadPort(0x60);
}

extern "C" void isr_irq2()
{
	return;
}

extern "C" void isr_com2()
{
	return;
}

extern "C" void isr_com1()
{
	return;
}

extern "C" void isr_lpt2()
{
	return;
}

extern "C" void isr_floppy_disk_drive()
{
	return;
}

extern "C" void isr_lpt1()
{
	return;
}

extern "C" void isr_cmos_real_time_clock()
{
	Console* console = Console::CurrentConsole;
	console->Write("!");
}

extern "C" void isr_irq9()
{
	return;
}

extern "C" void isr_irq10()
{
	return;
}

extern "C" void isr_irq11()
{
	return;
}

extern "C" void isr_mouse()
{
	return;
}

extern "C" void isr_numeric_coprocessor()
{
	return;
}

extern "C" void isr_hard_disk_drive()
{
	return;
}

extern "C" void isr_irq15()
{
	return;
}

extern "C" void isr_syscall()
{
	return;
}
