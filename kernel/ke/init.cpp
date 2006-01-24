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

/*ObjectCopy::ObjectCopy()
{
	//attributes = new LinkedList();
	id = 0;
	refs = 0;
	name[0] = 0;
	query = 0;
	size = -1;
	type = OBJECT;
	//parent = 0;
	//child = 0;
	//sibling = 0;
	//next = 0;
	//prev = 0;
	wait = false;
}

ObjectCopy::~ObjectCopy()
{
}*/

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
	console->Write("Copyright (C) 2003-2006 Andrew Harper\n");
	console->Write("Version 1.0 Alpha\n\n");
	console->Write("Loading...");

	Breakpoint();

	for (int i=0; i<1; i++)
	{
		char* a = new char[256];
		char* b = new char[512];
		char* c = new char[256];
		char* d = new char[256];
		Debug("a", (unsigned)a);
		Debug("b", (unsigned)b);
		Debug("c", (unsigned)c);
		Debug("d", (unsigned)d);
		//Memory::FillBuffer(a, 3, 256);
		//Memory::FillBuffer(b, 3, 512);
		Memory::FillBuffer(c, 3, 256);
		//delete a;
		//delete b;
		//delete c;
	}
	//new Process("/Floppy Disk/Desktop/System/Init");
	/*unsigned char* a = new unsigned char[4512];
	Object* file = Ob::Open("/Floppy Disk/Desktop/System/Init");
	file->Read(a);
	console->Write((char*)a);*/

	console->Write(" done");
	
	if (Ps::GetError() != OK)
		console->Write("\n\nCould not load 'Init'. System halted.");
}

void Kernel::Breakpoint()
{
}
