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

void lights();

extern "C" int _start()
{
	new Thread(&lights);
	Sleep(7500);
	GetCurrentProcess()->Terminate();
}

void lights()
{
	Device* c = (Device*)Open("/Devices/Console");
	bool left = true, alt = false;
	int count = 0;
	while (1)
	{
		if (count++ > 6)
		{
			left = !left;
			alt = false;
			c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
			c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 29, 15);
			c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 49, 15);
			count = 0;
		}
		if (left)
		{
			if (alt)
			{
				c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
				c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 29, 15);
			}
			else
			{
				c->Control(CONSOLE_SET_BACKGROUND_COLOR, Blue);
				c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 29, 15);
			}
		}
		else
		{
			if (alt)
			{
				c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
				c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 49, 15);
			}
			else
			{
				c->Control(CONSOLE_SET_BACKGROUND_COLOR, Blue);
				c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 49, 15);
			}
		}
		alt = !alt;
		Sleep(70);
	}
}
