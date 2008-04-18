/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* User initialization
* Desktop Core Application
****************************************/

#include <desktop.h>
using namespace Desktop;

int main()
{
	Object* c = Open("/System/Devices/Console");
	c->Write(".");
	new Driver("/Boot Disk/Desktop/Drivers/Null", DONT_OPEN);
	new Driver("/Boot Disk/Desktop/Drivers/Keyboard", DONT_OPEN);
	c->Write(".\n\n");

	new Process("/Boot Disk/Desktop/System/Command Shell", WAIT, 0);
	if (GetError() != STATUS_OK)
		c->Write("Could not load shell: 'Command Shell'");
	else
	{
		c->Write("Desktop is shutting down...");
		Shutdown();
	}
}
