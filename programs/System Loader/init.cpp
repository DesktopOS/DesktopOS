/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* User initialization
* Desktop Core Application
****************************************/

#include <desktop.h>
using namespace Desktop;

extern "C" int _start()
{
	Object* c = Open("/System/Devices/Console");
	c->Write(".");
	new Driver("/Floppy Disk/Desktop/Drivers/Keyboard");
	c->Write(".\n\n");

	new Process("/Floppy Disk/Desktop/Command Shell", 0, true);
	if (GetError() != OK)
	{
		c->Write("Could not load shell: 'Command Shell'");
		GetCurrentProcess()->Terminate();
	}
	else
	{
		c->Write("Desktop is shutting down...");
		Shutdown();
	}
}
