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
	//Sleep(5000);
	Object* c = Open("/Devices/Console");
	c->Write("IT WORKS");
	while (1);
}
