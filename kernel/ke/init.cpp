/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* System initialization thread
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

void Kernel::SystemInit()
{
	Ob::Initialize();
	Object* c = new Object("/Timers");
	Console::CurrentConsole->Write(".");
	Console::CurrentConsole->WriteLine(" done!\n\nLoading complete. Press any key to reboot.");

	bool left = true, alt = false;
	int count = 0;
	unsigned short* fb = (unsigned short*)0xC00B8000;
	while (1)
	{
		if (count++ > 6)
		{
			left = !left;
			alt = false;
			*(fb + 15*80 + 30) = ' ';
			*(fb + 15*80 + 50) = ' ';
			count = 0;
		}
		if (left)
		{
			if (alt)
				*(fb + 15*80 + 30) = ' ';
			else
				*(fb + 15*80 + 30) = ' ' | 0x9000;
		}
		else
		{
			if (alt)
				*(fb + 15*80 + 50) = ' ';
			else
				*(fb + 15*80 + 50) = ' ' | 0x9000;
		}
		alt = !alt;
		Process::Sleep(80);
	}
}
