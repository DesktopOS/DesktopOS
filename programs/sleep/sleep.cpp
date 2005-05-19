/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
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
		Object* c = Open("/Devices/Console");
		c->Write("Usage: sleep milliseconds\n\n");
	}
	else
	{
		unsigned time = ToInteger(buf);
		Sleep(time);
	}
	GetCurrentProcess()->Terminate();
}
