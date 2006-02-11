/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Test
* Desktop Core Application
****************************************/

#include <desktop.h>
using namespace Desktop;

void Thread2();

int main()
{
	Event* e = new Event("/System/Event1");
	new Thread(&Thread2);
	Object* c = Open("/System/Devices/Console");
	c->Write("Tester\n");

	for (int i=0; i< 10; i++)
	{
		e->Wait();
		c->Write("Trigger\n");
	}
}

void Thread2()
{
	Event* ev = (Event*)Open("/System/Event1", false);
	for (int i=0; i< 10; i++)
	{
		Sleep(500);
		ev->Pulse();
	}
}
