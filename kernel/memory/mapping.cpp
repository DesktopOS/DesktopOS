/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* Mapping object
* Desktop Core Component
****************************************/

#include <memory.h>
#include <process.h>
#include <runtime.h>
using namespace Kernel;

/*Mapping* Kernel::CreateMapping(const std::string& name, int flags, CreateObjectMode createMode, Object* file, fileoffset size)
{
	if (name == "")
	{
		if (createMode == OPEN_ONLY)
			throw NotFoundException();
		if (createMode != CREATE_ONLY && createMode != OPEN_OR_CREATE)
			throw InvalidParameterException();
		return new Mapping(0, file, (unsigned)size, flags);
	}

	Object* uncasted = Open(name.c_str());
	if (createMode == OPEN_OR_CREATE)
	{
		if (uncasted)
		{
			if (Mapping* object = dynamic_cast<Mapping*>(uncasted))
				return object;
			throw IncorrectTypeException();
		}
		return new Mapping(0, file, (unsigned)size, flags);
	}
	else if (createMode == CREATE_ONLY)
	{
		if (uncasted)
			throw AlreadyExistsException();
		return new Mapping(0, file, (unsigned)size, flags);
	}
	else if (createMode == OPEN_ONLY)
	{
		if (uncasted)
		{
			if (Mapping* object = dynamic_cast<Mapping*>(uncasted))
				return object;
			throw IncorrectTypeException();
		}
		throw NotFoundException();
	}
	else
	{
		throw InvalidParameterException();
	}
}

Mapping::Mapping(const char* name, Object* file, unsigned size, Flags flags)
: Object(name)
{
	canHaveChildren = false;
	this->flags = flags & (READ_ONLY | LARGE_PAGES | IMMEDIATE_ALLOCATION | COPY_ON_WRITE);
	this->file = file;
	this->size = Align(size, 0x1000);
	base = 0;
	originalProcess = 0;
}

void* Mapping::Map(void* base, Process* process)
{
	if (!process)
		process = GetCurrentProcess();
	if (this->base)
	{
		void* newbase = AllocateUserVirtualMemory(size, flags | SHARED, base, this, process);
		return newbase;
	}
	else
	{
		this->base = AllocateUserVirtualMemory(size, flags | IMMEDIATE_ALLOCATION, base, 0, process);
		if (this->base)
		{
			originalProcess = process;
			//process->
		}
		//TODO: Original process is terminated
		//TODO: Panic when process opened and mapped a non-existing mapping
		return this->base;
	}
	return 0;
}
*/
void* Kernel::MapByHandle(unsigned handle, void* base, unsigned process)
{
	/*Mapping* m = (Mapping*)GetObjectFromHandle(handle);
	if (!m || !dynamic_cast<Mapping*>(m))
		return 0;
	Process* p = (Process*)GetObjectFromHandle(process);
	if (!p || !dynamic_cast<Process*>(p))
		p = 0;
	return m->Map(base, p);*/
}
