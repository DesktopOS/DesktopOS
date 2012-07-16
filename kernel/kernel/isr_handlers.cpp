/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* Interrupt Service Request Handler
* Desktop Core Component
****************************************/

#include <exceptions.h>
#include <kernel.h>
using namespace Kernel;

extern "C" void isr_divide_error()
{
	throw DivideByZeroException();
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
	Panic("Overflow");
}

extern "C" void isr_bounds_check()
{
	Panic("Bounds check");
}

extern "C" void isr_invalid_opcode()
{
	Panic("Invalid opcode");
}

extern "C" void isr_coprocessor_not_available()
{
	return;
}

extern "C" void isr_double_fault()
{
	Panic("Double fault");
}

extern "C" void isr_coprocessor_segment_overrun()
{
	Panic("Coprocessor segment overrun");
}

extern "C" void isr_invalid_tss()
{
	Panic("Invalid TSS");
}

extern "C" void isr_segment_not_present()
{
	Panic("Segment not present");
}

extern "C" void isr_stack_exception()
{
	Panic("Stack exception");
}

extern "C" void isr_general_protection_exception(unsigned error)
{
	Panic("General protection exception", reinterpret_cast<void*>(error));
}

extern "C" void isr_coprocessor_error()
{
	Panic("Coprocessor error");
}
