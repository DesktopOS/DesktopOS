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
	typedef struct
	{
		unsigned short limit;
		unsigned long base;
	} __attribute__ ((packed)) GlobalDescriptor;
	GlobalDescriptor lgdt;
	lgdt.limit = 63;
	lgdt.base = (unsigned long)&gdt;
	asm volatile("lgdt %0": :"m"(lgdt));
	
	load_segments();
}
