/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Global descriptor table
* Desktop Core Component
****************************************/

#include <mm.h>
using namespace Kernel::Memory;

Segments::Segments()
{
	GDTEntry null;
	null.base = 0;
	null.base2 = 0;
	null.base3 = 0;
	null.limit = 0;
	null.settings = 0;
	gdt[0] = null;

	GDTEntry code;
	code.base = 0;
	code.base2 = 0;
	code.base3 = 0;
	code.limit = 0xFFFF;
	code.settings = 0xCF9A;
	gdt[1] = code;

	GDTEntry data;
	data.base = 0;
	data.base2 = 0;
	data.base3 = 0;
	data.limit = 0xFFFF;
	data.settings = 0xCF92;
	gdt[2] = data;

	GDTEntry code_ring3;
	code_ring3.base = 0;
	code_ring3.base2 = 0;
	code_ring3.base3 = 0;
	code_ring3.limit = 0xFFFF;
	code_ring3.settings = 0xCFFA;
	gdt[3] = code_ring3;

	GDTEntry data_ring3;
	data_ring3.base = 0;
	data_ring3.base2 = 0;
	data_ring3.base3 = 0;
	data_ring3.limit = 0xFFFF;
	data_ring3.settings = 0xCFF2;
	gdt[4] = data_ring3;
}

void Segments::LoadGlobalDescriptorTable()
{	
	GlobalDescriptorTable lgdt;
	lgdt.limit = 63;
	lgdt.base = (unsigned long)&gdt;
	__asm__ __volatile__ ("lgdt %0": :"m"(lgdt));
	load_segments();
}
