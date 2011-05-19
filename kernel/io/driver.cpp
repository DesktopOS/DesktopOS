/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* Device driver manager
* Desktop Core Component
****************************************/

#include <debug.h>
#include <exceptions.h>
#include <io.h>
#include <kernel.h>
#include <malloc.h>
#include <memory>
#include <process.h>
#include <runtime.h>
#include <string>
#include <support/elf.h>
using namespace Kernel;

extern bool keUsermode;
extern Process* psSystemProcess;

Driver* Kernel::CreateDriver(const std::string& name, int flags, void* address, unsigned size)
{
	return new Driver(name, flags, address, size);
}

Driver::Driver(const std::string& name, int flags, void* address, unsigned size)
: Object(nullptr, flags), control(nullptr), mount(nullptr), read(nullptr),
  query(nullptr), write(nullptr)
{
	char*		image;
	std::string	driverName;

	if (address)
	{
		image = reinterpret_cast<char*>(address);
	}
	else
	{
		Object* file = Open(name.c_str());
		image = new char[file->GetSize()];
		file->Read(image, file->GetSize());
	}
	driverName = FilenameFromPath(name);

	type = DRIVER;

	CopyString(this->name, "/System/Drivers/", 1024);
	ConcatenateString(this->name, driverName.c_str(), 1024);

	Status create = Create();
	if (create != STATUS_OK)
	{
		SetError(create);
		delete this;
		return;
	}

	ElfInfo ei;
	ei.name = this->name;
	ei.image = image;
	ei.type = ElfInfo::DRIVER;
	psSystemProcess->library.push_back(ei);
	ElfInfo* elfInfo = &psSystemProcess->library.back();

	ParseElf(elfInfo, LOADER_IMMEDIATE_RESOLVE);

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
}
