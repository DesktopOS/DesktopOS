/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Commandline Shell
* Desktop Core Application
****************************************/

#include <desktop.h>
using namespace Desktop;

extern "C" int _start()
{
	Object* c = Open("/Devices/Console");
	c->Write("FileSystem/Desktop/System32> ");
	c->Write("\n\nThis shell does not yet do anything. Watch the pretty lights instead.");
	GetCurrentThread()->Terminate();
}
