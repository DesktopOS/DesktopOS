/****************************************
* Desktop Operating System
* Version 1.0 Pre-alpha
* Copyright (C) 1996-2003 Andrew Harper
* 
* Basic Input/Output driver
* Desktop Core Component
****************************************/

#include "io/io.h"
using namespace Kernel;

void IO::WritePort(unsigned char port, unsigned char val)
{
	__asm__ __volatile__ ("outb %%al, %%dx" :: "a" (val), "d" (port));
}

unsigned char IO::ReadPort(unsigned char port)
{
	unsigned char _v;
	__asm__ __volatile__ ("inb %%dx,%%al":"=a" (_v):"d" (port));
	return _v;
}

void IO::Wait()
{
	__asm__ __volatile__ ("jmp 1f\n 1:\tjmp 1f\n 1:" ::);
}
