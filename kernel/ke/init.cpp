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

//void Lights();

void Kernel::SystemInit()
{
	Floppy* flp = new Floppy("/Devices/Floppy");
	new Object("/Drivers");
	Fat12* fs = new Fat12("/FileSystem", flp);
	Console* console = (Console*)Ob::Open("/Devices/Console");
	console->WriteLine(" done!\n\nLoading complete. Press any key to reboot.");
	if (File* f = (File*)Ob::Open("/FileSystem/Desktop/System32/Test.txt"))
	{
		unsigned char* text = (unsigned char*)Memory::Allocate(f->GetSize()+1);
		f->Read(text, true);
		console->Write(text);
	}
	else
		console->Write("File not found");
	
	/*new Thread(&Lights);
	while (1)
	{
		Process::Sleep(100);
		Console::CurrentConsole->Write("*");
	}*/
}

/*void Lights()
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
		Process::Sleep(70);
	}
}*/
