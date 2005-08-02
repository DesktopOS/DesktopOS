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
using namespace Kernel::Ps;

extern unsigned char* psKernel;
extern unsigned char* psKernelSymtab;
extern char* psKernelStrtab;
extern unsigned psKernelSize;

void Kernel::SystemInit()
{
	Object* console = Ob::Open("/System/Devices/Console");
	Floppy* flp = new Floppy("/System/Devices/Floppy");
	Fat12* fs = new Fat12("/Floppy Disk", flp);
	Ob::ChangeDirectory("/Floppy Disk/Desktop/System");
	console->Write(".");

	Object* kernel = Ob::Open("/Floppy Disk/Desktop/System/Kernel");
	psKernel = new unsigned char[kernel->GetSize()];
	kernel->Read(psKernel);
	ElfHeader* elf = (ElfHeader*)psKernel;
	ElfSection* sec;
	sec = (ElfSection*)(psKernel + elf->shtab_offset + elf->shtab_ent_size * 6);
	unsigned strtab = (unsigned)(psKernel + sec->offset);
	for (int i = 0; i < elf->num_shs; i++)
    {
        sec = (ElfSection*)(psKernel + elf->shtab_offset + elf->shtab_ent_size * i);
		if (Runtime::CompareString(".symtab", (char*)(strtab + sec->name)))
		{
			psKernelSymtab = sec->offset + psKernel;
			psKernelSize = sec->size;
		}
		if (Runtime::CompareString(".strtab", (char*)(strtab + sec->name)))
		{
			psKernelStrtab = (char*)(sec->offset + psKernel);
		}
	}
	console->Write(".");

	Io::AddDriver(&Keyboard::InitializeDriver);
	new Driver("/Floppy Disk/Desktop/Drivers/Null");
	new Process("/Floppy Disk/Desktop/System/Init");
	if (Ps::GetError() != OK)
		console->Write("\n\nCould not load 'Init'. System halted.");
}

void Kernel::Breakpoint()
{
}
