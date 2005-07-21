/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Display version information
* Desktop Core Application
****************************************/

#include <desktop.h>
using namespace Desktop;

extern "C" int _start()
{
	ChangeDirectory("/Timers");
	while (1);
	Shutdown();
	Object* c = Open("/Devices/Console");
	c->Write("DLL test\n\n");
	GetCurrentProcess()->Terminate();
}
