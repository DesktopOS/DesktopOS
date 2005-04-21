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
	Sleep(5000);
	unsigned short* p = (unsigned short*)0xC00B8004;
	//Console* c = (Console*)Open("/Devices/Console");
	//if (c)
		*p = 0x0C00 | '!';
	//c->WriteLine("IT WORKS");
	while (1);
}
