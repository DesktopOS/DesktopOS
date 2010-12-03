/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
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

Mapping::Mapping(const Mapping& rhs)
: Object(rhs)
{
}

void* Mapping::Map(void* base, Process* process)
{
	param[0] = handle;
	param[1] = (unsigned)base;
	param[2] = (unsigned)process;
	SYSCALL(MAPPING_MAP);
	return (void*)retval;
}
