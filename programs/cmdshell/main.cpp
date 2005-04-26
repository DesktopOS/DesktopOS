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
	unsigned short* p = (unsigned short*)0xC00B8000;
	*p = 3;
	Object* c = Open("/Devices/Console");
	//while (true)
	//{
		c->Write("*");
		while (1);
	//	Sleep(100);
	//}
}
