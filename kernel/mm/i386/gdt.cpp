/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Global descriptor table (i386 specific)
* Desktop Core Component
****************************************/

#include "mm.h"
using namespace Kernel::Memory;

//GlobalDescriptorTable gdt[256];

void Segments::LoadGlobalDescriptorTable()
{
	//GlobalDescriptorTable* tablePtr = gdt;
	asm volatile("lgdt (%0)": :"p"(&gdt));
	load_segments();
}
