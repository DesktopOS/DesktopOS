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
	Arguments args;
	GetArguments(&args);
	if (args.numArguments == 0)
	{
		Object* c = Open("/Devices/Console");
		c->Write("Usage: sleep milliseconds\n\n");
	}
	else
	{
		unsigned time = ToInteger(args.arguments);
		Sleep(time);
	}
	GetCurrentProcess()->Terminate();
}
