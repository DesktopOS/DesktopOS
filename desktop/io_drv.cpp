/***************************************************************
* Desktop Advanced Operating System
* io.cpp
* Copyright (C) 2000 Andrew Harper
* Version 1.00.0004
***************************************************************/

#include "io.h"

void _io::out(unsigned short port, unsigned short val)
{
	/* This sends data out a port */
	/* The commands below save the registers */
	asm("push %edx");
	asm("push %ebx");
	asm("push %eax");
	/* Send the data out */
	asm("mov %esp,%ebx");
	asm("add $16,%ebx");
	asm("mov %ebx,%edx");
	asm("add $4,%ebx");
	asm("mov %ebx,%eax");
	/* Restore registers */
	asm("pop %eax");
	asm("pop %ebx");
	asm("pop %edx");
}