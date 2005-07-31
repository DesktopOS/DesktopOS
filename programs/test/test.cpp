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
	GetError();
	while (1);
	Object* c = Open("/Devices/Console");
	c->Write("DLL test\n\n");
	while (1);
	GetCurrentProcess()->Terminate();
}
