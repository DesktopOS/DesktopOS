/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* Interrupt Descriptor Table
* Desktop Core Component
****************************************/

#include <io.h>
#include <kernel.h>
#include <kernel_p.h>
using namespace Kernel;
using namespace Kernel::Private;

InterruptRequest request[256];
InterruptTable table;
unsigned keInterrupts[256];

void Kernel::PrvLoadInterruptTable()
{
	table.limit = 0x7FF;
	table.base = request;
	asm volatile("lidt (%%eax) ": :"a" (&table));
}

void Kernel::PrvInitializeInterrupts()
{
	for (int i = 0; i < 256; i++)
	{
		SetInterruptHandler(i, &isr, GateType::KernelTrap);
	}

	// Initialize PICs
	IoWritePort(0x20, 0x11);
	IoWaitPort();
	IoWritePort(0xA0, 0x11);
	IoWaitPort();
	IoWritePort(0x21, 0x20);
	IoWaitPort();
	IoWritePort(0xA1, 0x28);
	IoWaitPort();
	IoWritePort(0x21, 0x4);
	IoWaitPort();
	IoWritePort(0xA1, 0x2);
	IoWaitPort();
	IoWritePort(0x21, 0x01);
	IoWaitPort();
	IoWritePort(0xA1, 0x01);
	IoWaitPort();

	for (int i=0; i<256; i++)
		keInterrupts[i] = (unsigned)defaultIsr;
}

void Kernel::Private::SetInterruptHandler(int number, void(*handler)(), GateType::Enum gateType)
{
	unsigned short selector = 0x08;
	unsigned short settings = gateType;
	unsigned offset = (unsigned)handler;

	asm volatile("movw %%cs,%0" :"=g"(selector));

	request[number].low_offset = (offset & 0xFFFF);
	request[number].selector = selector;
	request[number].reserved = 0;
	request[number].settings = settings;
	request[number].high_offset = (offset >> 16);
}

void Kernel::IoRegisterInterrupt(int number, void (*handler)())
{
	keInterrupts[number] = (unsigned)handler;
}
