/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Sleep
* Desktop Core Application
****************************************/

#include <desktop.h>
using namespace Desktop;

int main(int argc, char* argv[])
{
	if (argc != 2)
	{
		Object* c = Open("/System/Devices/Console");
		c->Write("Usage: sleep milliseconds\n");
		c->Write("Pauses for 'milliseconds' milliseconds.\n\n");
	}
	else
	{
		unsigned time = ToInteger(argv[1]);
		Sleep(time);
	}
}
