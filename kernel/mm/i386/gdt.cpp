/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Global descriptor table (i386 specific)
* Desktop Core Component
****************************************/

#include "mm.h"
#include <io.h>
using namespace Kernel::Memory;

//GlobalDescriptorTable gdt[256];

void Segments::LoadGlobalDescriptorTable()
{
	//GlobalDescriptorTable* tablePtr = gdt;
	asm volatile("lgdt (%0)": :"p"(&gdt));
	Console* console;
	console = Console::CurrentConsole;
	unsigned long* tablePtr = (unsigned long*)&gdt;
	console->WriteLine((unsigned int)tablePtr);
	console->WriteLine(*tablePtr);
	console->WriteLine(*tablePtr+4);
	console->WriteLine(*tablePtr+8);
	load_segments();
}
