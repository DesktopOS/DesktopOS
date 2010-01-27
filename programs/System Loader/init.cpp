/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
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
	std::string str("/TEST");
	c->Write("Created str");
	CreateDriver(str);//"/Boot Disk/Desktop/Drivers/Null");
	c->Write("CreateDriver");
	CreateDriver("/Boot Disk/Desktop/Drivers/Keyboard");
	c->Write(".\n\n");

	CreateProcess("/Boot Disk/Desktop/System/Command Shell", WAIT);
	if (GetError() != STATUS_OK)
		c->Write("Could not load shell: 'Command Shell'");
	else
	{
		c->Write("Desktop is shutting down...");
		Shutdown();
	}
}
