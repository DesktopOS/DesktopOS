/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* Mapping object
* Desktop Core Component
****************************************/

#include <memory.h>
#include <process.h>
#include <runtime.h>
using namespace Kernel;

Mapping::Mapping(const char* name, Object* file, unsigned size, Flags flags)
: Object(name)
{
	type = MAPPING;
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
		void* newbase = AllocateVirtualUserMemory(size, flags | SHARED, base, this, process);
		return newbase;
	}
	else
	{
		this->base = AllocateVirtualUserMemory(size, flags | IMMEDIATE_ALLOCATION, base, 0, process);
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

void* Kernel::MapByHandle(unsigned handle, void* base, unsigned process)
{
	Mapping* m = (Mapping*)GetObjectFromHandle(handle);
	if (!m || m->type != MAPPING)
		return 0;
	Process* p = (Process*)GetObjectFromHandle(process);
	if (!p || p->type != PROCESS)
		p = 0;
	return m->Map(base, p);
}
