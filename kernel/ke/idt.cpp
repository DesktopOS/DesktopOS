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

InterruptRequest Interrupts::request[256];
InterruptTable Interrupts::table;

void Interrupts::LoadInterruptTable()
{
	table.limit = 256 * (sizeof(InterruptRequest)-1);
	table.base = request;

	InterruptTable* tablePtr = &table;

	asm volatile("LIDT (%0) ": :"p" (tablePtr));
}

Interrupts::Interrupts()
{
	for (int i = 0; i < 256; i++)
	{
		AddInterrupt(i, &isr, Ring0);
	}
}

void Interrupts::InitPIC()
{
	Port* p = (Port*)Ob::Open("/Devices/Port");
	unsigned char a1, a2;
	a1=p->Read(0x21);
    a2=p->Read(0xA1);

    p->Write(0x20, 0x11);
    p->Wait();
    p->Write(0x20, 0x11);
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
	p->Write(0x21, a1);
    p->Write(0xA1, a2);
}

void Interrupts::AddInterrupt(int number, void(*handler)(), Ring ring)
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
	asm("sti");
}

void Kernel::IoDisableInterrupts()
{
	asm("cli");
}
