/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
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
	{
		AddInterrupt(i, &isr, Ring0);
	}

	Port* p = (Port*)Ob::Open("/System/Devices/Port");

    p->Write(0x20, 0x11);
    p->Wait();
	p->Write(0xA0, 0x11);
    p->Wait();
    p->Write(0x21, 0x20);
    p->Wait();
    p->Write(0xA1, 0x28);
    p->Wait();
    p->Write(0x21, 0x4);
    p->Wait();
    p->Write(0xA1, 0x2);
    p->Wait();

	p->Write(0x21, 0x01);
    p->Wait();
    p->Write(0xA1, 0x01);
    p->Wait();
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

void Io::EnableInterrupts()
{
	asm("sti");
}

void Io::DisableInterrupts()
{
	asm("cli");
}

void Io::RegisterInterrupt(int number, void (*handler)())
{
	keInterrupts[number] = (unsigned)handler;
}
