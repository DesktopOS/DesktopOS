/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Executable loader
* Desktop Core Component
****************************************/

#include <kernel.h>
#include <algorithm>
#include <list>
#include <dtl.h>
using namespace Kernel;
using namespace std;
using namespace Kernel::Ps;

extern Process* psCurrentProcess;
unsigned psNextElf;


ElfInfo::ElfInfo()
{
	relocation = 0;
	relocationSize = 0;
}

ElfInfo::ElfInfo(unsigned num)
{
	number = num;
}

bool ElfInfo::operator==(const char* rhs)
{
	return Runtime::CompareString(name, rhs);
}

bool ElfInfo::operator==(const ElfInfo* rei)
{
	return number == rei->number;
}

Status Kernel::PsLoadLibrary(const char* name, ExecutableType type)
{
	unsigned offset;
	Queue libs;
	GenericItem* lib;
	void* load;
	char* loadPath = new char[1024];

	ElfInfo* elfInfo;
	if (type == PROGRAM)
	{
		psCurrentProcess->elfInfo = new ElfInfo();
		elfInfo = psCurrentProcess->elfInfo;
		elfInfo->resolve = 0;
		elfInfo->number = 0;
	}
	else
	{
		ObGetFullPath(loadPath, name);
		list<ElfInfo*>::iterator itr = ptrfind(psCurrentProcess->elfInfo->library.begin(), psCurrentProcess->elfInfo->library.end(), loadPath);
		if (itr != psCurrentProcess->elfInfo->library.end())
			return STATUS_OK;

		elfInfo = new ElfInfo();
		elfInfo->name = new char[RtlStringLength(loadPath) + 1];
		RtlCopyString(elfInfo->name, loadPath, RtlStringLength(loadPath)+1);
		elfInfo->number = psNextElf++;
		psCurrentProcess->elfInfo->library.push_back(elfInfo);
	}
	unsigned base = 0;

    char* img;
	if (type == PROGRAM)
		img = psCurrentProcess->imageContent;
	else
	{
		Object* file = Ob::Open(name);
		img = new char[file->GetSize()];
		file->Read(img, file->GetSize());
	}
    
    ElfHeader* elf = (ElfHeader*)img;
	ElfSegment* seg;
	ElfDynamic* dyn;
	if (elf->magic[0] != 0x7F || elf->magic[1] != 'E' || elf->magic[2] != 'L' || elf->magic[3] != 'F')
	{
		delete[] loadPath;
		if (type != PROGRAM)
			delete[] img;
		return INVALID_IMAGE;
	}
	if (elf->bitness != 1 || elf->endian != 1 || elf->ver_1 != 1 || ((elf->file_type == 2 && type != PROGRAM) || (elf->file_type == 3 && type != LIBRARY) || elf->file_type < 2 || elf->file_type > 3) || elf->machine != 3 || elf->ver_2 != 1)
	{
		delete[] loadPath;
		if (type != PROGRAM)
			delete[] img;
		return INVALID_IMAGE;
	}

    for (int i = 0; i < elf->num_phs; i++)
    {
        seg = (ElfSegment*)(img + elf->phtab_offset + elf->phtab_ent_size * i);
        if (seg->type == 2)			// DYNAMIC
		{
			offset = seg->offset;
			while ((dyn = (ElfDynamic*)(img + offset)))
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
						psCurrentProcess->elfInfo->resolve = MmAllocateVirtualUserMemory();
						memcpy(psCurrentProcess->elfInfo->resolve, (void*)user_resolve_symbol, 4096);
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

			while (!libs.IsEmpty())
			{
				lib = (GenericItem*)libs.Dequeue();
				RtlCopyString(loadPath, "/Boot Disk/Desktop/Libraries/", 1024);
				RtlConcatenateString(loadPath, elfInfo->string + lib->value + 3, 1024);
				delete lib;
				loadPath[RtlStringLength(loadPath)-3] = 0;
				if (PsLoadLibrary(loadPath) != STATUS_OK)
				{
					delete[] loadPath;
					if (type != PROGRAM)
						delete[] img;
					while (!libs.IsEmpty())
						delete (GenericItem*)libs.Dequeue();
					return INVALID_IMAGE;
				}
			}
			
			if (elfInfo->relocation && type == LIBRARY)
			{
				ElfRelocation *rel, *psRel;
				ElfSymbol *sym, *psSym;
				for (char* i = elfInfo->relocation; i < elfInfo->relocation + elfInfo->relocationSize; i += 8)
				{
					rel = (ElfRelocation*)i;
					sym = (ElfSymbol*)(elfInfo->symbol + ((rel->info >> 8) * 16));
					unsigned* gotEntry = (unsigned*)(rel->offset + base);

					for (char* i = psCurrentProcess->elfInfo->relocation; i < psCurrentProcess->elfInfo->relocation + psCurrentProcess->elfInfo->relocationSize; i += 8)
					{
						psRel = (ElfRelocation*)i;
						psSym = (ElfSymbol*)(psCurrentProcess->elfInfo->symbol + ((psRel->info >> 8) * 16));
						if (Runtime::CompareString(elfInfo->string + sym->name, psCurrentProcess->elfInfo->string + psSym->name))
						{
							if (sym->value)
							{
								unsigned* oldval = (unsigned*)(sym->value + base);
								unsigned* newval = (unsigned*)psRel->offset;
								*newval = *oldval;
							}
							*gotEntry = psRel->offset;
							break;
						}
					}
					if (!*gotEntry)
					{
						if (sym->value)
						{
							*gotEntry = sym->value + base;
						}
						else
						{
							*gotEntry = (unsigned)PsResolveSymbolByName(elfInfo->string + sym->name);
						}
					}
				}
			}
			
			if (elfInfo->jumpRelocation && type == LIBRARY)
			{
				ElfRelocation* rel;
				ElfSymbol* sym;
				for (char* i = elfInfo->jumpRelocation; i < elfInfo->jumpRelocation + elfInfo->pltRelocationSize; i += 8)
				{
					rel = (ElfRelocation*)i;
					sym = (ElfSymbol*)(elfInfo->symbol + ((rel->info >> 8) * 16));
					unsigned* gotEntry = (unsigned*)(rel->offset + base);
					*gotEntry = (sym->value ? sym->value : *gotEntry) + base;
				}
			}
		}
		else if(seg->type == 1)		// LOAD
		{
			if (type == PROGRAM)
			{
				load = MmAllocateVirtualUserMemory(seg->mem_size, NONE, (void*)seg->virt_adr);
				if (!load)
				{
					delete[] loadPath;
					if (type != PROGRAM)
						delete[] img;
					return INVALID_IMAGE;
				}
				memcpy((void*)seg->virt_adr, (img + seg->offset), seg->disk_size);
			}
			else
			{
				if (base)
				{
					if (!MmAllocateVirtualUserMemory(seg->mem_size, NONE, (void*)(seg->virt_adr + base)))
					{
						delete[] loadPath;
						if (type != PROGRAM)
							delete[] img;
						return INVALID_IMAGE;
					}
				}
				else
				{
					base = (unsigned)MmAllocateVirtualUserMemory(seg->mem_size);
					if (!base)
					{
						delete[] loadPath;
						if (type != PROGRAM)
							delete[] img;
						return INVALID_IMAGE;
					}
				}
				memcpy((void*)(base + seg->virt_adr), (img + seg->offset), seg->disk_size);
			}
		}
	}

	elfInfo->base = base;
	delete[] loadPath;
	if (type != PROGRAM)
		delete[] img;
	return STATUS_OK;
}

void* Kernel::PsResolveSymbolByName(char* name)
{
	ElfInfo* lib;
	ElfSymbol* sym;
	list<ElfInfo*>::iterator itr;

	for (itr = psCurrentProcess->elfInfo->library.begin(); itr != psCurrentProcess->elfInfo->library.end(); ++itr)
	{
		lib = *itr;
		for (char* i=lib->symbol; i<lib->string; i += 16)
		{
			sym = (ElfSymbol*)i;
			if (sym->info >> 4 == 1)
			{
				if (Runtime::CompareString(name, lib->string + sym->name)) {
					return (void*)(lib->base + sym->value);
				}
			}
		}
	}
	return 0;
}

void* Ps::ResolveSymbol(unsigned library, unsigned index)
{
	//Debug("lib", library);
	//Debug("idx", index);
	ElfInfo* lib;
	ElfInfo* elfInfo;
	list<ElfInfo*>::iterator itr;
	if (library)
	{

		ElfInfo elfComp(library);
		list<ElfInfo*>::iterator itr = ptrfind(psCurrentProcess->elfInfo->library.begin(), psCurrentProcess->elfInfo->library.end(), &elfComp);
		if (itr == psCurrentProcess->elfInfo->library.end())
			PsCrash(psCurrentProcess, "Library not found", library);

		elfInfo = *itr;
	}
	else
		elfInfo = psCurrentProcess->elfInfo;

	ElfRelocation* rel = (ElfRelocation*)(elfInfo->jumpRelocation + index/8 * 8);
	ElfSymbol* sym = (ElfSymbol*)(elfInfo->symbol + (rel->info >> 8) * 16);
	unsigned length = RtlStringLength(elfInfo->string + sym->name) + 1;
	char* name = new char[length];
	RtlCopyString(name, elfInfo->string + sym->name, length);

	for (itr = psCurrentProcess->elfInfo->library.begin(); itr != psCurrentProcess->elfInfo->library.end(); ++itr)
	{
		lib = *itr;
		for (char* i=lib->symbol; i<lib->string; i += 16)
		{
			sym = (ElfSymbol*)i;
			if (sym->info >> 4 == 1)
			{
				if (Runtime::CompareString(name, lib->string + sym->name))
				{
					DbgPrintf("Loader %s %x", name, sym->value);
					*(elfInfo->got + index/8 + 3) = lib->base + sym->value;
					delete[] name;
					return (void*)(lib->base + sym->value);
				}
			}
		}
	}
	delete[] name;
	PsCrash(psCurrentProcess, "Library function not found", index);
	return 0;
}
