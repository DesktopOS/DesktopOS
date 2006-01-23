/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Sleep
* Desktop Core Application
****************************************/

#include <desktop.h>
using namespace Desktop;

extern "C" int _start()
{
	char buf[256];
	GetArguments(buf);
	if (buf[0] == 0)
	{
		Object* c = Open("/System/Devices/Console");
		c->Write("Usage: sleep milliseconds\n\n");
	}
	else
	{
		unsigned time = ToInteger(buf);
		GetCurrentProcess()->Terminate();
		Sleep(time);
		GetCurrentProcess()->Terminate();
		while (1);
	}
	GetCurrentProcess()->Terminate();
}
