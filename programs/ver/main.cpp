/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Display version information
* Desktop Core Application
****************************************/

#include <desktop.h>
using namespace Desktop;

extern "C" int _start()
{
	Object* c = Open("/System/Devices/Console");
	c->Write("Desktop Operating System\n");
	c->Write("Version 1.0 Alpha\n");
	c->Write("Copyright (C)2003-2005 Andrew Harper\n\n");
	GetCurrentProcess()->Terminate();
}
