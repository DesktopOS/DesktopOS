/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* Device driver manager
* Desktop Core Component
****************************************/

#include <debug.h>
#include <exceptions.h>
#include <io.h>
#include <kernel.h>
#include <malloc.h>
#include <process.h>
#include <runtime.h>
using namespace Kernel;

unsigned char* psKernel;
unsigned char* psKernelSymtab;
char* psKernelStrtab;
unsigned psKernelSize;
extern bool keUsermode;

Driver* Kernel::CreateDriver(const std::string& name, int flags, void* start, unsigned size)
{
	return new Driver(name.c_str(), flags, (unsigned)start, size);
}

Driver::Driver(const char* drvName, int flags, unsigned start, unsigned size)
: Object(0, flags)
{
	if (keUsermode)
		start = size = 0;
	char* img;
	unsigned base;
	unsigned driverSize;
	char* driverName = new char[256];

	if (start)
	{
		img = (char*)start;
		driverSize = size + 0x1000;
		for (int i=StringLength(drvName)-1; i>=0; i--)
		{
			if (drvName[i] == '/')
			{
				CopyString(driverName, drvName+i+1, 256);
				break;
			}
		}
	}
	else
	{
		Object* file = Open(drvName);
		if (!file)
		{
			SetError(STATUS_NOT_FOUND);
			return;
		}
		img = new char[file->GetSize()];
		file->Read(img, file->GetSize());
		file->GetName(driverName);
		driverSize = file->GetSize()+0x1000;
	}

	base = (unsigned)memalign(0x1000, driverSize);
    type = DRIVER;
	CopyString(name, "/System/Drivers/", 1024);
	ConcatenateString(name, driverName, 1024);
	delete[] driverName;
	Status create = Create();
	if (create != STATUS_OK)
	{
		SetError(create);
		delete this;
		return;
	}

	read = 0;
	control = 0;

	ElfHeader* elf = (ElfHeader*)img;
	ElfSegment* seg;
	ElfDynamic* dyn;
	ElfSymbol* sym;
	ElfInfo* elfInfo = new ElfInfo();

	if (elf->magic[0] != 0x7F || elf->magic[1] != 'E' || elf->magic[2] != 'L' || elf->magic[3] != 'F')
		return;
	if (elf->bitness != 1 || elf->endian != 1 || elf->ver_1 != 1 || elf->machine != 3 || elf->ver_2 != 1)
		return;

    for (int i = 0; i < elf->num_phs; i++)
    {
        seg = (ElfSegment*)(img + elf->phtab_offset + elf->phtab_ent_size * i);
        if (seg->type == 2)			// DYNAMIC
		{
			unsigned offset = seg->offset;
			while ((dyn = (ElfDynamic*)(img + offset)))
			{
				if (dyn->type == 0) // NULL
					break;
				if (dyn->type == 2) // PLTRELSZ
					elfInfo->pltRelocationSize = (unsigned)dyn->ptr;
				if (dyn->type == 3) // PLTGOT
					elfInfo->got = (unsigned*)(dyn->ptr + base);
				if (dyn->type == 5)	// STRTAB
					elfInfo->string = (char*)dyn->ptr + base;
				if (dyn->type == 6) // SYMTAB
					elfInfo->symbol = (char*)dyn->ptr + base;
				if (dyn->type == 17) // REL
				{
					elfInfo->relocation = (char*)dyn->ptr + base;
					DbgPrintf("Relocation base: 0x%x", dyn->ptr);
				}
				if (dyn->type == 18) // RELSZ
					elfInfo->relocationSize = (unsigned)dyn->ptr;
				if (dyn->type == 23) // JMPREL
					elfInfo->jumpRelocation = (char*)dyn->ptr + base;
				offset += 8;
			}
		}
		else if(seg->type == 1)		// LOAD
		{
			DbgPrintf("Driver() loading '%s', segment vaddr 0x%X, offset 0x%X, disk size 0x%X, base+vaddr 0x%X", drvName, seg->virt_adr, seg->offset,
				seg->disk_size, base + seg->virt_adr);
			memcpy((void*)(base + seg->virt_adr), (img + seg->offset), seg->disk_size);
		}
	}

	if (!start)
		delete[] img;

	if (elfInfo->relocation)
	{
		ElfRelocation* rel;
		ElfSymbol* sym;
		ElfSymbol* kSym;
		for (char* i = elfInfo->relocation; i < elfInfo->relocation + elfInfo->relocationSize; i += 8)
		{
			rel = (ElfRelocation*)i;
			sym = (ElfSymbol*)(elfInfo->symbol + ((rel->info >> 8) * 16));
			unsigned* gotEntry = (unsigned*)(rel->offset + base);
			DbgPrintf("ElfRelocation info=0x%x, offset=0x%x", rel->info, rel->offset);
			DbgPrintf("ElfSymbol: %s, sym.name=0x%x, sym.value=0x%x, sym.index=0x%x, sym.info=0x%x",
										elfInfo->string + sym->name, sym->name, sym->value, sym->index, sym->info);
			int type = rel->info & 0xFF;

			if (sym->value && sym->value < 0xc0000000)
			{
				sym->value += base;
			}
			else if (sym->name)
			{
				bool found = false;
				for (unsigned char* i=psKernelSymtab; i<psKernelSymtab + psKernelSize; i += 16)
				{
					kSym = (ElfSymbol*)i;
					if ((kSym->info >> 4 == 1) || (kSym->info >> 4 == 2))
					{
						if (!strcmp(elfInfo->string + sym->name, psKernelStrtab + kSym->name))
						{
							sym->value = kSym->value;
							DbgPrintf("kSym->value 0x%X, name '%s'", kSym->value, elfInfo->string + sym->name);
							found = true;
							break;
						}
					}
				}
				if (!found)
				{
					DbgPrintf("Could not resolve symbol: %s, sym.name=0x%x, sym.value=0x%x, sym.index=0x%x, sym.info=0x%x",
							elfInfo->string + sym->name, sym->name, sym->value, sym->index, sym->info);
					Panic("Could not resolve symbol while loading driver");
				}
			}

			switch (type)
			{
			case 1:		// R_386_32
			case 6:		// R_386_GLOB_DAT
				DbgPrintf("R_386_32 or R_386_GLOB_DAT *gotEntry=0x%x, sym->value 0x%X, rel->offset 0x%X, rel->info 0x%X", *gotEntry, sym->value, rel->offset, rel->info);
				*gotEntry += sym->value;
				break;
			case 2:		// R_386_PC32
				DbgPrintf("R_386_PC32 *gotEntry=0x%x, sym->value 0x%X, rel->offset 0x%X, rel->info 0x%X, gotEntry 0x%X", *gotEntry, sym->value, rel->offset, rel->info, gotEntry);
				*gotEntry = *gotEntry + sym->value - (unsigned)gotEntry;
				DbgPrintf("R_386_PC32 result: 0x%x", *gotEntry);
				break;
			case 8:		// R_386_RELATIVE
				DbgPrintf("R_386_RELATIVE: *gotEntry=0x%x, gotEntry=0x%x", *gotEntry, gotEntry);
				*gotEntry += base;
				break;
			default:
				Panic("Unhandled relocation type while loading driver", type, rel->offset);
			}
		}
	}

	if (elfInfo->jumpRelocation)
	{
		ElfRelocation* rel;
		ElfSymbol* sym;
		ElfSymbol* kSym;
		for (char* i = elfInfo->jumpRelocation; i < elfInfo->jumpRelocation + elfInfo->pltRelocationSize; i += 8)
		{
			rel = (ElfRelocation*)i;
			sym = (ElfSymbol*)(elfInfo->symbol + ((rel->info >> 8) * 16));
			unsigned* gotEntry = (unsigned*)(rel->offset + base);
			if (sym->value)
			{
				*gotEntry = sym->value + base;
				DbgPrintf("JMPREL sym->value 0x%X, rel->offset 0x%X", sym->value, rel->offset);
			}
			else
			{
				bool found = false;
				for (unsigned char* i=psKernelSymtab; i<psKernelSymtab + psKernelSize; i += 16)
				{
					kSym = (ElfSymbol*)i;
					if ((kSym->info >> 4 == 1) || (kSym->info >> 4 == 2))
					{
						if (CompareString(elfInfo->string + sym->name, psKernelStrtab + kSym->name))
						{
							*gotEntry = kSym->value;
							DbgPrintf("kSym->value 0x%X, name '%s'", kSym->value, elfInfo->string + sym->name);
							found = true;
							break;
						}
					}
				}
				if (!found)
				{
					DbgPrintf("Could not resolve symbol: %s", elfInfo->string + sym->name);
					Panic("Could not resolve symbol while loading driver");
				}
			}
		}
	}

	control = 0;
	mount = 0;
	query = 0;
	read = 0;
	write = 0;
	for (char* i=elfInfo->symbol; i<elfInfo->string; i += 16)
	{
		sym = (ElfSymbol*)i;
		if (sym->info >> 4 == 1)
		{
			if (CompareString("_init", elfInfo->string + sym->name))
			{
				void (*_init)() = (void(*)())(base + sym->value);
				DbgPrintf("Calling _init: 0x%x", _init);
				_init();
			}
			if (CompareString("InitializeDriver", elfInfo->string + sym->name))
			{
				Status (*init)(Driver*) = (Status(*)(Driver*))(base + sym->value);
				Status ret = init(this);
				if (ret != STATUS_OK)
				{
					SetError(ret);
					return;
				}
			}
			if (CompareString("Control", elfInfo->string + sym->name))
				control = (int(*)(void*, int, int, int, int, int, int))(base + sym->value);
			if (CompareString("Mount", elfInfo->string + sym->name))
				mount = (Status(*)(void*, void*, const char*))(base + sym->value);
			if (CompareString("Query", elfInfo->string + sym->name))
				query = (fileoffset(*)(void*, void*, QueryType, void*, fileoffset, fileoffset))(base + sym->value);
			if (CompareString("Read", elfInfo->string + sym->name))
				read = (fileoffset(*)(void*, char*, fileoffset,  fileoffset))(base + sym->value);
			if (CompareString("Write", elfInfo->string + sym->name))
				write = (fileoffset(*)(void*, const char*, fileoffset, fileoffset))(base + sym->value);
		}
	}
	SetError(STATUS_OK);
	DbgPrintf("Driver '%s' initialized.", drvName);
	delete elfInfo;
}
