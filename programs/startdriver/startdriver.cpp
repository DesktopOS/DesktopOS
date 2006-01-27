/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Load driver
* Desktop Core Application
****************************************/

#include <desktop.h>
using namespace Desktop;

extern "C" int _start()
{
	Object* c = Open("/System/Devices/Console");
	char buf[256];
	char buf2[256];
	CopyString(buf2, "/Floppy Disk/Desktop/Drivers/");
	
	GetArguments(buf);
	if (buf[0] == 0)
		c->Write("Usage: loaddrv filename\n\n");
	else
	{
		ConcatenateString(buf2, buf);
		new Driver(buf2);
		c->Write("Driver loaded\n\n");
	}
	GetCurrentProcess()->Terminate();
}
