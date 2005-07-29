/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Shutdown and restart procedures
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

void Kernel::Reboot()
{
	return;
	while (1);
	Panic("IT WORKS!!");
	Port* p = (Port*)Ob::Open("/Devices/Port");
	p->Write(0x64, 0xFE);
}
