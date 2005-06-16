/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Echo
* Desktop Core Application
****************************************/

#include <desktop.h>
using namespace Desktop;

extern "C" int _start()
{
	char buf[256];
	Object* c = Open("/Devices/Console");
	GetArguments(buf);
	c->Write(buf);
	c->Write("\n");
	GetCurrentProcess()->Terminate();
}
