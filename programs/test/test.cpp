/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Test
* Desktop Core Application
****************************************/

#include <desktop.h>
#include <list>
using namespace Desktop;

int main()
{
	Object* c = Open("/System/Devices/Console");
	Timer* t1 = new Timer("/System/Timers/1", 1000);
	Timer* t2 = new Timer("/System/Timers/2", 5000);
	c->Write("Test\n");
	//WaitForMultipleObjects({t1, t2, 0}, false, 0);
	c->Write("Done waiting\n\n");
}
