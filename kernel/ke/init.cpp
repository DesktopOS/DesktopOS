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
Multiboot* keMultiboot;

void Kernel::SystemInit()
{
	if (keMultiboot->mods_count < 3)
		Panic("Some drivers required for Desktop to start have not loaded");

	MultibootModule* mod = (MultibootModule*)(keMultiboot->mods_addr + 0xc0000000);
	psKernel = (unsigned char*)(mod->start + 0xc0000000);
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
			psKernelStrtab = (char*)(sec->offset + psKernel);
	}

	mod++;
	for (int i=1; i<keMultiboot->mods_count; i++, mod++)
		new Driver(mod->name + 0xc0000000, mod->start + 0xc0000000, mod->end - mod->start);

	Object* console = Ob::Open("/System/Devices/Console");
	console->Write("Desktop Operating System\n");
	console->Write("Copyright (C) 2003-2005 Andrew Harper\n");
	console->Write("Version 1.0 Alpha\n\n");
	console->Write("Loading...");

	Breakpoint();

	//Ob::ChangeDirectory("/Floppy Disk/Desktop/System");
	//Ob::ChangeDirectory("/Floppy Disk/Desktop");
	//Ob::ChangeDirectory("/Floppy Disk/boot");
	//Ob::ChangeDirectory("/Floppy Disk/Desktop/Drivers");
	
	//Object* dir = new Object();
	for (int i=0; i<1; i++)
	{
		//new Object();
		//new char[1024];
		Ob::ChangeDirectory("/Floppy Disk/Desktop/System");
		Ob::Open("/Floppy Disk/boot/menu.cfg", false);
	}
	Ob::ChangeDirectory("/Floppy Disk/Desktop/System");

	while (1);

	//char* buf = new char[1024];
	
	Ob::Open("/Floppy Disk/Desktop/System/Init", false);
	Ob::Open("/Floppy Disk/Desktop/Drivers/Keyboard", false);
	Ob::Open("/Floppy Disk/Desktop/Drivers/Keyboard", false);
	Ob::Open("/Floppy Disk/Desktop/Drivers/Keyboard", false);
	Ob::Open("/Floppy Disk/Desktop/Drivers/Keyboard", false);
	Ob::Open("/Floppy Disk/Desktop/Drivers/Keyboard", false);
	//new Process("/Floppy Disk/Desktop/System/Init");
	while (1);
	if (Ps::GetError() != OK)
		console->Write("\n\nCould not load 'Init'. System halted.");
}

void Kernel::Breakpoint()
{
}
