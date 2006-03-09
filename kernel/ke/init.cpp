/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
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
unsigned keUptime;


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
	for (unsigned i=1; i<keMultiboot->mods_count; i++, mod++)
		new Driver(mod->name + 0xc0000000, mod->start + 0xc0000000, mod->end - mod->start);

	Object* console = Ob::Open("/System/Devices/Console");
	console->Write("Desktop Operating System\n");
	console->Write("Copyright (C) 2003-2006 Andrew Harper\n");
	console->Write("Version 1.0 Alpha\n\n");
	console->Write("Loading...");

	Device* floppy = (Device*)Ob::Open("/System/Devices/Floppy");
	ObMount(floppy, "/Floppy Disk", "Fat");
	console->Write(".");

	new Driver("/Floppy Disk/Desktop/Drivers/Cache");
	Device* cache = (Device*)Ob::Open("/System/Devices/Layered/Cache");
	floppy->Attach(cache);
	ObChangeDirectory("/Floppy Disk/Desktop");
	console->Write(".");

	/*new Driver("/Floppy Disk/Desktop/Drivers/Keyboard");
	if (Ob::Open("/System/Devices/Keyboard"))
		Debug("OPENED KEY");
	new Driver("/Floppy Disk/Desktop/Drivers/Null");
	if (Ob::Open("/System/Devices/Null"))
		Debug("OPENED NULL");

	new Process("/Floppy Disk/Desktop/System/System Loader");
	if (Ps::GetError() != OK)
		console->Write("\n\nCould not load 'System Loader'. System halted.");*/

	ObChangeDirectory("/System/Drivers");
	new Process("/Floppy Disk/Desktop/Utilities/dir");
	ObChangeDirectory("/System/Devices");
	new Process("/Floppy Disk/Desktop/Utilities/dir");
}

unsigned Kernel::KeGetUptime()
{
	return keUptime * 10;
}

void Kernel::Breakpoint()
{
}
