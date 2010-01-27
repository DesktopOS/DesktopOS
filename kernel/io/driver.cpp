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
#include <string>
#include <support/elf.h>
using namespace Kernel;
using namespace std;

extern bool keUsermode;
extern Process* psSystemProcess;

Driver* Kernel::CreateDriver(const std::string& name, int flags, void* start, unsigned size)
{
	return new Driver(name.c_str(), flags, (unsigned)start, size);
}

Driver::Driver(const char* drvName, int flags, unsigned start, unsigned size)
: Object(0, flags)
{
	char* img;
	string driverName;

	if (start)
	{
		img = (char*)start;
	}
	else
	{
		Object* file = Open(drvName);
		if (!file)
		{
			throw new NotFoundException();
			return;
		}
		img = new char[file->GetSize()];
		file->Read(img, file->GetSize());
	}
	driverName = FilenameFromPath(drvName);

	type = DRIVER;
	CopyString(name, "/System/Drivers/", 1024);
	ConcatenateString(name, driverName.c_str(), 1024);

	Status create = Create();
	if (create != STATUS_OK)
	{
		SetError(create);
		delete this;
		return;
	}

	ElfInfo ei;
	ei.name = name;
	ei.image = img;
	ei.type = ElfInfo::DRIVER;
	psSystemProcess->library.push_back(ei);
	ElfInfo* elfInfo = &psSystemProcess->library.back();

	ParseElf(elfInfo, LOADER_IMMEDIATE_RESOLVE);

	control = 0;
	mount = 0;
	query = 0;
	read = 0;
	write = 0;

	unsigned base = elfInfo->base;
	for (char* i=elfInfo->symbol; i<elfInfo->string; i += 16)
	{
		ElfSymbol* sym = (ElfSymbol*)i;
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
}
