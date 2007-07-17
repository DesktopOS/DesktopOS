/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Shutdown and restart procedures
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

void Kernel::Reboot()
{
	IoWritePort(0x64, 0xFE);
}
