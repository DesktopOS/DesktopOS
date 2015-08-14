/****************************************
* Muon Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* User initialization
* Muon Core Application
****************************************/

#include <desktop.h>
#include <exception>
using namespace Muon;

int main()
{
	Object* c = Open("/System/Devices/Console");
	c->Write(".");
	CreateDriver("/Boot Disk/Muon/Drivers/Null");
	c->Write(".");
	CreateDriver("/Boot Disk/Muon/Drivers/Keyboard");
	c->Write(".\n\n");

	CreateProcess("/Boot Disk/Muon/System/Command Shell", WAIT);
	if (GetError() != STATUS_OK)
		c->Write("Could not load shell: 'Command Shell'");
	else
	{
		c->Write("Muon is shutting down...");
		Shutdown();
	}
}
