/****************************************
* Desktop Operating System
* Version 1.0 Pre-alpha
* Copyright (C) 1996-2003 Andrew Harper
* 
* Interrupt Descriptor Table
* Desktop Core Component
****************************************/

#include "intr.h"
#include "io.h"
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
	Port pic1(0x21);
	Port pic2(0xA1);
	Port pic1a(0x20);
	Port pic2a(0xA0);
	unsigned char a1, a2;

	a1=pic1.Read();
    a2=pic2.Read();

    pic1a.Write(0x10+0x01);
    Io::WaitPort();
    pic2a.Write(0x10+0x01);
    Io::WaitPort();
    pic1.Write(0x20);
    Io::WaitPort();
    pic2.Write(0x28);
    Io::WaitPort();
    pic1.Write(4);
    Io::WaitPort();
    pic2.Write(2);
    Io::WaitPort();

	pic1.Write(0x01);
    Io::WaitPort();
    pic2.Write(0x01);
    Io::WaitPort();

    pic1.Write(a1);
    pic2.Write(a2);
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
