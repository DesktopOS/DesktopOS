/***************************************************************
* Desktop Advanced Operating System
* Interrupts Driver
* Copyright (C) 2000 Andrew Harper
* Version 1.00.0018
***************************************************************/

#include "interrupts.h"

void _interrupts::on()
{
	/* Enable IRQs */
	asm("mov $0xFF,%al");
	asm("out %al,$0xA1");
	asm("out %al,$0x21");
	/* Enable NMIs */
	asm("in $0x70,%al");
	asm("xor $0x80,%al");
	asm("out %al,$0x70");
	/* Enable maskable interrupts */
	asm("sti");
}