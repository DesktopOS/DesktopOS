/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Shutdown and restart procedures
* Desktop Core Component
****************************************/

#include <ke.h>
#include <io.h>
using namespace Kernel;

void Kernel::Reboot()
{
	Port keyb(0x64);
	keyb.Write(0xFE);
}
