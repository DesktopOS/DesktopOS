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

Object* c;
void ThreadTest();

extern "C" int _start()
{
	c = Open("/Devices/Console");
	new Thread(&ThreadTest);
	c->Write("FileSystem/Desktop/System32> ");
	c->Write("\n\nThis shell does not yet do anything. Watch the pretty lights instead.");
	GetCurrentThread()->Terminate();
}

void ThreadTest()
{
	while (1)
	{
		c->Write("%");
		Sleep(200);
	}
}
