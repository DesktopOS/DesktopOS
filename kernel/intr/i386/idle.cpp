/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Idle loop (i386 specific)
* Desktop Core Component
****************************************/

#include "intr.h"
#include <io.h>
using namespace Kernel;

void Kernel::IdleLoop()
{
	while (true)
		asm("hlt");
}
