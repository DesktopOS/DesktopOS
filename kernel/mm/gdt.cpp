/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Global descriptor table
* Desktop Core Component
****************************************/

#include "mm.h"
#include <io.h>
using namespace Kernel::Memory;

//GlobalDescriptorTable gdt[256];

Segments::Segments()
{
	GlobalDescriptorTable null;
	null.base = 0;
	null.base2 = 0;
	null.base3 = 0;
	null.limit = 0;
	null.settings = 0;
	GlobalDescriptorTable code;
	code.base = 0;
	code.base2 = 0;
	code.base3 = 0;
	code.limit = 0xFFFF;
	code.settings = 0xCF9A;
	gdt[0] = null;
	gdt[1] = code;
	GlobalDescriptorTable data;
	data.base = 0;
	data.base2 = 0;
	data.base3 = 0;
	data.limit = 0xFFFF;
	data.settings = 0xCF92;
	gdt[2] = data;
	Console* console = Console::CurrentConsole;
	console->WriteLine((int)&gdt);
}
