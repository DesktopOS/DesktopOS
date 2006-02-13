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

int main(int argc, char* argv[])
{
	Object* c = Open("/System/Devices/Console");
	for (int i=1; i<argc; i++)
	{
		c->Write(argv[i]);
		if (i < argc - 1)
			c->Write(" ");
	}
	c->Write("\n");
}
