/***************************************************************
* Desktop Advanced Operating System
* floppy_drv.cpp
* Copyright (C) 2000 Andrew Harper
* Version 1.00.0017
***************************************************************/

#include "floppy_drv.h"

int floppy_drv::off()
{
	/* Save registers. */
	asm("push %ax");
	asm("push %dx");
	/* Disable primary floppy. */
	asm("mov $0x4,%al");
	asm("mov $0x03F2,%dx");
	asm("out %al,%dx");
	/* Disable secondard floppy (if existant). */
	asm("mov $0x0372,%dx");
	asm("out %al,%dx");
	/* Restore registers. */
	asm("pop %dx");
	asm("pop %ax");
	return 0;
}

int floppy_drv::request(char* name, _adfs* ptr, char* arg1, int arg2, int arg3)
{
	return 0;
}