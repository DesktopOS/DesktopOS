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
	Timer* t1 = new Timer("/System/Timers/1", 2000, false);
	Timer* t2 = new Timer("/System/Timers/2", 8000, false);
	Object* objects[2];
	objects[0] = t1;
	objects[1] = t2;
	c->Write("Test\n");
	int response = WaitForMultipleObjects(2, objects, false);
	Debug("Response", response);
	c->Write("Done waiting\n\n");
}
