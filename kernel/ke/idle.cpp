/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Idle loop
* Desktop Core Component
****************************************/

#include <ke.h>
#include <io.h>
using namespace Kernel;

void Kernel::IdleLoop()
{
	while (true)
		asm("hlt");
}
