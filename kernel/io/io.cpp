/****************************************
* Desktop Operating System
* Version 1.0 Pre-alpha
* Copyright (C) 1996-2003 Andrew Harper
* 
* Basic Input/Output driver
* Desktop Core Component
****************************************/

#include <io.h>
using namespace Kernel;
using namespace Kernel::Io;

Port::Port(unsigned char port)
{
	this->port = port;
}

void Port::Write(unsigned char val)
{
	__asm__ __volatile__ ("outb %%al, %%dx" :: "a" (val), "d" (port));
}

unsigned char Port::Read()
{
	unsigned char _v;
	__asm__ __volatile__ ("inb %%dx,%%al":"=a" (_v):"d" (port));
	return _v;
}

void Io::WaitPort()
{
	__asm__ ("jmp 1f\n 1:\tjmp 1f\n 1:");
}

void Port::SetPort(unsigned char port)
{
	this->port = port;
}
