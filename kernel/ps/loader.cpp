/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Executable loader
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;
using namespace Kernel::Ps;

extern Process* psCurrentProcess;
unsigned psNextElf;


ElfInfo::ElfInfo()
{
}

Status Ps::LoadLibrary(char* name, ExecutableType type)
{
	//Object* c = Ob::Open("/Devices/Console");
	//char debug[256];

	unsigned offset;
	Queue libs;
	GenericItem* lib;
	void* load;
	char* loadPath = new char[256];

	ElfInfo* elfInfo;
	if (type == PROGRAM)
	{
		elfInfo = &psCurrentProcess->elfInfo;
		elfInfo->library = new LinkedList();
		elfInfo->resolve = 0;
	}
	else
	{
		ElfInfo* elfInfo = new ElfInfo();
		elfInfo->number = psNextElf++;
		psCurrentProcess->elfInfo.library->AddItem(elfInfo);
	}
	unsigned base = 0;

    unsigned char* img;
	if (type == PROGRAM)
		img = psCurrentProcess->imageContent;
	else
	{
		Object* file = Ob::Open(name);
		img = new unsigned char[file->GetSize()];
		file->Read(img);
	}
    
    ElfHeader* elf = (ElfHeader*)img;
	ElfSegment* seg;
	ElfDynamic* dyn;
	if (elf->magic[0] != 0x7F || elf->magic[1] != 'E' || elf->magic[2] != 'L' || elf->magic[3] != 'F')
		return INVALID_IMAGE;
	if (elf->bitness != 1 || elf->endian != 1 || elf->ver_1 != 1 || ((elf->file_type == 2 && type != PROGRAM) || (elf->file_type == 3 && type != LIBRARY) || elf->file_type < 2 || elf->file_type > 3) || elf->machine != 3 || elf->ver_2 != 1)
		return INVALID_IMAGE;

    for (int i = 0; i < elf->num_phs; i++)
    {
        seg = (ElfSegment*)(img + elf->phtab_offset + elf->phtab_ent_size * i);
        if (seg->type == 2)			// DYNAMIC
		{
			offset = seg->offset;
			while (dyn = (ElfDynamic*)(img + offset))
			{
				if (dyn->type == 0) // NULL
					break;
				if (dyn->type == 1)	// NEEDED
					libs.Enqueue(new GenericItem(dyn->ptr));
				if (dyn->type == 2) // PLTRELSZ
					elfInfo->relocationSize = (unsigned)dyn->ptr + base;
				if (dyn->type == 3) // PLTGOT
				{	
					elfInfo->got = (unsigned*)(dyn->ptr + base);
					if (!psCurrentProcess->elfInfo.resolve)
					{
						psCurrentProcess->elfInfo.resolve = Memory::AllocateVirtualMemory(4096);
						Memory::Copy((void*)user_resolve_symbol, psCurrentProcess->elfInfo.resolve, 4096);
					}
					*(elfInfo->got+1) = elfInfo->number;
					*(elfInfo->got+2) = (unsigned)psCurrentProcess->elfInfo.resolve;
				}
				if (dyn->type == 5)	// STRTAB
					elfInfo->string = (char*)dyn->ptr + base;
				if (dyn->type == 6) // SYMTAB
					elfInfo->symbol = (char*)dyn->ptr + base;
				if (dyn->type == 17) // REL
					elfInfo->relocation = (char*)dyn->ptr + base;
				if (dyn->type == 18) // RELSZ
					elfInfo->relocationSize = (unsigned)dyn->ptr + base;
				if (dyn->type == 23) // JMPREL
					elfInfo->relocation = (char*)dyn->ptr + base;
				offset += 8;
			}
			
			while (!libs.IsEmpty())
			{
				lib = (GenericItem*)libs.Dequeue();
				Runtime::CopyString(loadPath, "/FileSystem/Desktop/Library/");
				Runtime::ConcatenateString(loadPath, elfInfo->string + lib->value + 3);
				loadPath[Runtime::StringLength(loadPath)-3] = 0;
				if (LoadLibrary(loadPath) != OK)
					return INVALID_IMAGE;
			}
		}
		else if(seg->type == 1)		// LOAD
		{
			if (type == PROGRAM)
			{
				load = Memory::AllocateVirtualMemory(seg->mem_size, seg->virt_adr);
				if (!load)
					return INVALID_IMAGE;
				Memory::Copy((img + seg->offset), (void*)seg->virt_adr, seg->disk_size);
			}
			else
			{
				if (base)
				{
					if (!Memory::AllocateVirtualMemory(seg->mem_size, seg->virt_adr + base))
						return INVALID_IMAGE;
				}
				else
				{
					base = (unsigned)Memory::AllocateVirtualMemory(seg->mem_size);
					if (!base)
						return INVALID_IMAGE;
				}
				Memory::Copy((img + seg->offset), (void*)(base + seg->virt_adr), seg->disk_size);
			}
		}
	}

	elfInfo->base = base;
	return OK;
}

void* Ps::ResolveSymbol(unsigned library, unsigned index)
{
	ElfRelocation* rel = (ElfRelocation*)(psCurrentProcess->elfInfo.relocation + index * 8);
	ElfSymbol* sym = (ElfSymbol*)(psCurrentProcess->elfInfo.symbol + (rel->info >> 8) * 16);
	char name[256];
	Runtime::CopyString(name, psCurrentProcess->elfInfo.string + sym->name);

	ElfInfo* lib;
	unsigned offset;
	psCurrentProcess->elfInfo.library->Reset();
	while (lib = (ElfInfo*)psCurrentProcess->elfInfo.library->CurrentItem())
	{
		for (char* i=lib->symbol; i<lib->string; i += 16)
		{
			sym = (ElfSymbol*)i;
			//if (sym->info >> 4 == 1)
			{
				if (Runtime::CompareString(name, lib->string + sym->name))
				{
					*(psCurrentProcess->elfInfo.got+index+3) = lib->base + sym->value;
					return (void*)(lib->base + sym->value);
				}
			}
		}
		psCurrentProcess->elfInfo.library->Next();
	}
	Crash(psCurrentProcess, "Library function not found", index);
}
