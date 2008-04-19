/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2008 Andrew Harper
* 
* Mapping object
* Desktop Core Library
****************************************/

#include <desktop.h>
using namespace Desktop;

extern unsigned long param[8];
extern unsigned long retval;

Mapping::Mapping(unsigned handle)
: Object(handle)
{
	type = MAPPING;
}

Mapping::Mapping(const char* name, Object* file, unsigned size, Flags flags)
{
	type = MAPPING;
	param[0] = MAPPING;
	param[1] = (unsigned)name;
	param[2] = (unsigned)file;
	param[3] = size;
	param[4] = flags;
	SYSCALL(OB_CREATE);
	handle = retval;
}

void* Mapping::Map(void* base, Process* process)
{
	param[0] = handle;
	param[1] = (unsigned)base;
	param[2] = (unsigned)process;
	SYSCALL(MAPPING_MAP);
	return (void*)retval;
}
