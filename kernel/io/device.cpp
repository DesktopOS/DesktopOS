/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Device driver manager
* Desktop Core Component
****************************************/

#include <io.h>
#include <ob.h>
#include <const.h>
using namespace Kernel;

Device::Device(char* name)
: Object(name)
{
	type = DEVICE;
}

Status Device::Control(int code, unsigned param1, unsigned param2, unsigned param3, unsigned param4)
{
	return NOT_IMPLEMENTED;
}

Status Io::Control(unsigned handle, int code, unsigned param1, unsigned param2, unsigned param3, unsigned param4)
{
	Device* device;
	if ((device = (Device*)Ob::GetObjectFromHandle(handle)) && device->type == DEVICE)
		return device->Control(code, param1, param2, param3, param4);
	else
		return INVALID_HANDLE;
}

Status Io::AddDriver(void(*address)())
{
	address();
}

/*Status Io::LoadDriver(char* path)
{
	Object* file = Ob::Open(path);
	unsigned char* img = new unsigned char[file->GetSize()];
	file->Read(img);
    
    ElfHeader* elf = (ElfHeader*)img;
	ElfSegment* seg;
	ElfDynamic* dyn;
	ElfInfo* elfInfo = new ElfInfo();

	if (elf->magic[0] != 0x7F || elf->magic[1] != 'E' || elf->magic[2] != 'L' || elf->magic[3] != 'F')
		return INVALID_IMAGE;
	if (elf->bitness != 1 || elf->endian != 1 || elf->ver_1 != 1 || elf->machine != 3 || elf->ver_2 != 1)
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
					elfInfo->pltRelocationSize = (unsigned)dyn->ptr;
				if (dyn->type == 3) // PLTGOT
				{	
					elfInfo->got = (unsigned*)(dyn->ptr + base);
					if (!psCurrentProcess->elfInfo->resolve)
					{
						psCurrentProcess->elfInfo->resolve = Memory::AllocateVirtualMemory(4096);
						Memory::Copy((void*)user_resolve_symbol, psCurrentProcess->elfInfo->resolve, 4096);
					}
					*(elfInfo->got+1) = elfInfo->number;
					*(elfInfo->got+2) = (unsigned)psCurrentProcess->elfInfo->resolve;
				}
				if (dyn->type == 5)	// STRTAB
					elfInfo->string = (char*)dyn->ptr + base;
				if (dyn->type == 6) // SYMTAB
					elfInfo->symbol = (char*)dyn->ptr + base;
				if (dyn->type == 17) // REL
					elfInfo->relocation = (char*)dyn->ptr + base;
				if (dyn->type == 18) // RELSZ
					elfInfo->relocationSize = (unsigned)dyn->ptr;
				if (dyn->type == 23) // JMPREL
					elfInfo->jumpRelocation = (char*)dyn->ptr + base;
				offset += 8;
			}
		}
		else if(seg->type == 1)		// LOAD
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
}*/
