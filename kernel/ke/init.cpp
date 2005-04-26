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

void Lights();

void Kernel::SystemInit()
{
	Console* console = (Console*)Ob::Open("/Devices/Console");
	new Thread(&Lights, Ps::GetCurrentProcess());
	Floppy* flp = new Floppy("/Devices/Floppy");
	Fat12* fs = new Fat12("/FileSystem", flp);
	console->WriteLine(" done!\n\nLoading command-line shell...");
	new Process("/FileSystem/Desktop/System32/Lights");
	console->WriteLine("AFSFSF");
	new Process("/FileSystem/Desktop/System32/CmdShell");
	console->WriteLine("AFSFSF");
}

void Lights()
{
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
			*(fb + 15*80 + 29) = ' ';
			*(fb + 15*80 + 31) = ' ';
			*(fb + 15*80 + 50) = ' ';
			*(fb + 15*80 + 49) = ' ';
			*(fb + 15*80 + 51) = ' ';
			count = 0;
		}
		if (left)
		{
			if (alt)
			{
				*(fb + 15*80 + 30) = ' ';
				*(fb + 15*80 + 29) = ' ';
				*(fb + 15*80 + 31) = ' ';
			}
			else
			{
				*(fb + 15*80 + 30) = ' ' | 0x9000;
				*(fb + 15*80 + 29) = ' ' | 0x9000;
				*(fb + 15*80 + 31) = ' ' | 0x9000;
			}
		}
		else
		{
			if (alt)
			{
				*(fb + 15*80 + 50) = ' ';
				*(fb + 15*80 + 49) = ' ';
				*(fb + 15*80 + 51) = ' ';
			}
			else
			{
				*(fb + 15*80 + 50) = ' ' | 0x9000;
				*(fb + 15*80 + 49) = ' ' | 0x9000;
				*(fb + 15*80 + 51) = ' ' | 0x9000;
			}
		}
		alt = !alt;
		Ps::Sleep(70);
	}
}
