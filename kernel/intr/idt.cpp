/****************************************
* Desktop Operating System
* Version 1.0 Pre-alpha
* Copyright (C) 1996-2003 Andrew Harper
* 
* Interrupt Descriptor Table
* Desktop Core Component
****************************************/

#include "intr/idt.h"
#include "intr/isr.h"
#include "io/io.h"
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
	IO io;
	unsigned char a1, a2;

	a1=io.ReadPort(0x21);
    a2=io.ReadPort(0xA1);

    io.WritePort(0x20, 0x10+0x01);
    io.Wait();
    io.WritePort(0xA0, 0x10+0x01);
    io.Wait();
    io.WritePort(0x21, 0x20);
    io.Wait();
    io.WritePort(0xA1, 0x28);
    io.Wait();
    io.WritePort(0x21, 4);
    io.Wait();
    io.WritePort(0xA1, 2);
    io.Wait();

	io.WritePort(0x21, 0x01);
    io.Wait();
    io.WritePort(0xA1, 0x01);
    io.Wait();

    io.WritePort(0x21, a1);
    io.WritePort(0xA1, a2);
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

void Interrupts::EnableInterrupts()
{
	asm("sti");
}

void Interrupts::DisableInterrupts()
{
	asm("cli");
}

