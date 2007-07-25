/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Idle loop
* Desktop Core Component
****************************************/

#include <private.h>

void Kernel::Private::Idle()
{
	while (true)
	{
		asm("hlt");
	}
}
