/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* System initialization thread
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

void Kernel::SystemInit()
{
	Console* console = (Console*)Ob::Open("/Devices/Console");
	Floppy* flp = new Floppy("/Devices/Floppy");
	Fat12* fs = new Fat12("/FileSystem", flp);
	console->Write(".\n\n");
	new Process("/FileSystem/Desktop/System32/CmdShell");
	new Process("/FileSystem/Desktop/System32/Lights");
}
