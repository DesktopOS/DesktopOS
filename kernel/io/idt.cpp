/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Interrupt Descriptor Table
* Desktop Core Component
****************************************/

#include <ke.h>
#include <ob.h>
#include <io.h>
using namespace Kernel;
using namespace Kernel::Io;

InterruptRequest request[256];
InterruptTable table;
unsigned keInterrupts[257];
bool ioInterruptsDisabled;

void Io::LoadInterruptTable()
{
	table.limit = 0x7FF;
	table.base = request;

	InterruptTable* tablePtr = &table;

	asm volatile("lidt (%0) ": :"p" (tablePtr));
}

void Io::InitializeInterrupts()
{
	for (int i = 0; i < 256; i++)
		AddInterrupt(i, &isr, Ring0);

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
	ioInterruptsDisabled = true;

	for (int i=0; i<257; i++)
		keInterrupts[i] = (unsigned)defaultIsr;
}

void Io::AddInterrupt(int number, void(*handler)(), Ring ring)
{
	unsigned short selector = 0x08;
	unsigned short settings = ring;
	unsigned int offset = (unsigned int)handler;

	asm volatile("movw %%cs,%0" :"=g"(selector));

	request[number].low_offset = (offset & 0xFFFF);
	request[number].selector = selector;
	request[number].settings = settings;
	request[number].high_offset = (offset >> 16);
}

void Kernel::IoEnableInterrupts()
{
	ioInterruptsDisabled = false;
	__asm__ __volatile__ ("sti");
}

void Kernel::IoDisableInterrupts()
{
	ioInterruptsDisabled = true;
	__asm__ __volatile__ ("cli");
}

void Io::RegisterInterrupt(int number, void (*handler)())
{
	keInterrupts[number] = (unsigned)handler;
}

/*unsigned char IoReadPort(unsigned short port)
{
	unsigned char _v;
	__asm__ __volatile__ ("inb %%dx,%%al":"=a" (_v):"d" (port));
	return _v;
}

void IoWritePort(unsigned short port, unsigned char val)
{
	__asm__ __volatile__ ("outb %%al, %%dx" :: "a" (val), "d" (port));
}

void IoWaitPort()
{
	__asm__ ("jmp 1f\n 1:\tjmp 1f\n 1:");
}*/
