/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Restart procedure
* Desktop Core Component
****************************************/

#include <kernel.h>
#include <io.h>
using namespace Kernel;

void Kernel::Reboot()
{
	IO::WritePort(0x64, 0xFE);
}
