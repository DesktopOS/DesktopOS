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
	Floppy* flp = new Floppy("/Devices/Floppy");
	new Object("/Drivers");
	Fat12* fs = new Fat12("/FileSystem", flp);
	new Process("/FileSystem/Desktop/System32/CmdShell");
	//File* f = (File*)Ob::Open("/FileSystem/Desktop/System32/CmdShell");
	Console* console = (Console*)Ob::Open("/Devices/Console");
	console->WriteLine(" done!\n\nLoading complete. Press any key to reboot.");
}
