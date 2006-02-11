/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Commandline Shell
* Desktop Core Application
****************************************/

#include <desktop.h>
using namespace Desktop;

int main()
{
	Device* c = (Device*)Open("/System/Devices/Console");
	new Driver("/Floppy Disk/Desktop/Drivers/Parallel Port");
	Device* port = (Device*)Open("/System/Devices/Parallel Port");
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
			port->Control(PARALLEL_WRITE_BITS, 0);
			count = 0;
		}
		if (left)
		{
			if (alt)
			{
				c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
				c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 29, 15);
				port->Control(PARALLEL_WRITE_BITS, 0);
			}
			else
			{
				c->Control(CONSOLE_SET_BACKGROUND_COLOR, Blue);
				c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 29, 15);
				port->Control(PARALLEL_WRITE_BITS, 0x80);
			}
		}
		else
		{
			if (alt)
			{
				c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
				c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 49, 15);
				port->Control(PARALLEL_WRITE_BITS, 0);
			}
			else
			{
				c->Control(CONSOLE_SET_BACKGROUND_COLOR, Blue);
				c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 49, 15);
				port->Control(PARALLEL_WRITE_BITS, 1);
			}
		}
		alt = !alt;
		Sleep(70);
	}
}
