/***************************************************************
* Desktop Advanced Operating System
* power.cpp
* Copyright (C) 2000 Andrew Harper
* Version 1.00.0003
***************************************************************/

#include "power.h"

void _power::halt()
{
	/* Call the processor instruction HaLT. */
	asm("hlt");
}