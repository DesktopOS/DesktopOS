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

void Lights();

int main()
{
	Thread* l = new Thread(&Lights);
	Device* k = (Device*)Open("/System/Devices/Keyboard");
	k->Control(KEYBOARD_GET_CHARACTER);
	l->Terminate();
}

void Lights()
{
	Device* c = (Device*)Open("/System/Devices/Console");
	Device* k = (Device*)Open("/System/Devices/Keyboard");
	new Driver("/Floppy Disk/Desktop/Drivers/Parallel Port");
	Device* port = (Device*)Open("/System/Devices/Parallel Port");
	bool left = true, alt = false;
	int count = 0, total = 0;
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
			k->Control(KEYBOARD_SET_LIGHTS, false, false, false);
			count = 0;
			total++;
		}

		if (total == 10)
		{
			for (int j=0; j<2; j++)
			{
				for (int i=0; i<4; i++)
				{
					c->Control(CONSOLE_SET_BACKGROUND_COLOR, Blue);
					c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 29, 15);
					port->Control(PARALLEL_WRITE_BITS, 0x80);
					k->Control(KEYBOARD_SET_LIGHTS, true, false, false);
					Sleep(30);

					c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
					c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 29, 15);
					port->Control(PARALLEL_WRITE_BITS, 0);
					k->Control(KEYBOARD_SET_LIGHTS, false, false, false);
					Sleep(161);

					c->Control(CONSOLE_SET_BACKGROUND_COLOR, Blue);
					c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 49, 15);
					port->Control(PARALLEL_WRITE_BITS, 1);
					k->Control(KEYBOARD_SET_LIGHTS, false, false, true);
					Sleep(30);

					c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
					c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 49, 15);
					port->Control(PARALLEL_WRITE_BITS, 0);
					k->Control(KEYBOARD_SET_LIGHTS, false, false, false);
					Sleep(161);
				}
			}
			total = 0;
		}

		if (left)
		{
			if (alt)
			{
				c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
				c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 29, 15);
				port->Control(PARALLEL_WRITE_BITS, 0);
				k->Control(KEYBOARD_SET_LIGHTS, false, false, false);
				Sleep(82);
			}
			else
			{
				c->Control(CONSOLE_SET_BACKGROUND_COLOR, Blue);
				c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 29, 15);
				port->Control(PARALLEL_WRITE_BITS, 0x80);
				k->Control(KEYBOARD_SET_LIGHTS, true, false, false);
				Sleep(33);
			}
		}
		else
		{
			if (alt)
			{
				c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
				c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 49, 15);
				port->Control(PARALLEL_WRITE_BITS, 0);
				k->Control(KEYBOARD_SET_LIGHTS, false, false, false);
				Sleep(82);
			}
			else
			{
				c->Control(CONSOLE_SET_BACKGROUND_COLOR, Blue);
				c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 49, 15);
				port->Control(PARALLEL_WRITE_BITS, 1);
				k->Control(KEYBOARD_SET_LIGHTS, false, false, true);
				Sleep(33);
			}
		}
		alt = !alt;
	}
}
