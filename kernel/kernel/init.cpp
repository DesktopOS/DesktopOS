/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* System initialization thread
* Desktop Core Component
****************************************/

#include <boot.h>
#include <debug.h>
#include <exception>
#include <io.h>
#include <kernel.h>
#include <process.h>
#include <runtime.h>
using namespace Kernel;

extern unsigned char* psKernel;
extern unsigned char* psKernelSymtab;
extern char* psKernelStrtab;
extern unsigned psKernelSize;
InitializationState keInitState;
Multiboot* keMultiboot;
unsigned keUptime;

void Kernel::SystemInit()
{
	DbgPrintf("Entered SystemInit");
	if (keMultiboot->mods_count < 3)
	{
		Panic("Some drivers required for Desktop to start have not loaded");
	}

	keInitState = PHASE_4_SCHEDULER;

	MultibootModule* mod = (MultibootModule*)(keMultiboot->mods_addr + 0xc0000000);
	psKernel = (unsigned char*)(mod->start + 0xc0000000);
	DbgPrintf("mod->start 0x%X, mod->end 0x%X", mod->start+0xc0000000, mod->end+0xc0000000);
	ElfHeader* elf = (ElfHeader*)psKernel;
	ElfSection* sec;
	sec = (ElfSection*)(psKernel + elf->shtab_offset + elf->shtab_ent_size * elf->shstrtab_index);
	unsigned strtab = (unsigned)(psKernel + sec->offset);
	for (int i = 0; i < elf->num_shs; i++)
    {
		DbgPrintf("ELF section %d", i);
        sec = (ElfSection*)(psKernel + elf->shtab_offset + elf->shtab_ent_size * i);
		if (CompareString(".symtab", (char*)(strtab + sec->name)))
		{
			DbgPrintf(".symtab sec->offset 0x%X, sec->size 0x%X", sec->offset, sec->size);
			psKernelSymtab = sec->offset + psKernel;
			psKernelSize = sec->size;
		}
		if (CompareString(".strtab", (char*)(strtab + sec->name)))
		{
			psKernelStrtab = (char*)(sec->offset + psKernel);
			DbgPrintf(".symtab sec->offset 0x%X, sec->size 0x%X", sec->offset, sec->size);
		}
	}

	mod++;
	for (unsigned i=1; i<keMultiboot->mods_count; i++, mod++)
		CreateDriver(mod->name + 0xc0000000, 0,(void*)(mod->start + 0xc0000000), mod->end - mod->start);

	keInitState = PHASE_5_DRIVERS;

	ObjectRAII console = Open("/System/Devices/Console");
	console->Write("Desktop Operating System\n");
	console->Write("Copyright (C) 2003-2012 Andrew Harper\n");
	console->Write("Version 1.0 Alpha\n\n");
	console->Write("Loading...");

	ObjectRAII bootDisk;
	if ((keMultiboot->boot_device & 0xFF000000) == 0x80000000)
		bootDisk = Open("/System/Devices/Hard Disk/Partition 1");
	else if ((keMultiboot->boot_device & 0xFF000000) > 0x80000000)
		bootDisk = Open("/System/Devices/CD-ROM");
	else
		bootDisk = Open("/System/Devices/Floppy");

	if (!bootDisk)
    {
		Panic("Could not open boot drive", reinterpret_cast<void*>(keMultiboot->boot_device));
    }

	if ((keMultiboot->boot_device & 0xFF000000) > 0x80000000)
	{
		if (ObMount(bootDisk.get(), "/Boot Disk", "Cdfs") != STATUS_OK)
			Panic("Desktop could not recognize the filesystem on the boot drive");
	}
	else
	{
		if (ObMount(bootDisk.get(), "/Boot Disk", "Fat") != STATUS_OK)
			Panic("Desktop could not recognize the filesystem on the boot drive");
	}
	console->Write(".");

#ifdef KDEBUGDISABLED
	CreateDriver("/Boot Disk/Desktop/Drivers/ConsoleLog");
	if (GetError() == STATUS_OK)
	{
		Device* log = (Device*)Open("/System/Devices/Layered/ConsoleLog");
		console->Attach(log);
		console->Write("\nDebugging enabled, using COM1\n");
	}
#endif

	if ((keMultiboot->boot_device & 0xFF000000) == 0)
	{
		CreateDriver("/Boot Disk/Desktop/Drivers/Cache");
		if (GetError() != STATUS_OK)
		{
			console->Write("\nError loading Cache driver (/Boot Disk/Desktop/Drivers/Cache)\n");
		}
		else
		{
			ObjectRAII cache = Open("/System/Devices/Layered/Cache");
			static_cast<Device*>(bootDisk.get())->Attach(static_cast<Device*>(cache.get()));
		}
	}

	ObChangeDirectory("/Boot Disk/Desktop");
	console->Write(".");

	keInitState = PHASE_6_COMPLETE;

	CreateProcess("/Boot Disk/Desktop/System/System Loader");
	if (GetError() != STATUS_OK)
		console->Write("\n\nCould not load 'System Loader'. System halted.");
}

void Kernel::TerminateHandler()
{
	static int tried_throw = 0;
	try
	{
		if (!tried_throw++)
		{
			throw;
		}
	}
	catch (std::exception& e)
	{
		Panic(e.what());
	}

	Panic("An unexpected exception has occurred");
}

unsigned Kernel::GetUptime()
{
	return keUptime * 10;
}

void Kernel::Breakpoint()
{
}
