/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Driver object
* Desktop Core Library
****************************************/

#include <desktop.h>
using namespace Desktop;

extern unsigned long param[8];
extern unsigned long retval;

Driver::Driver(const char* name, int flags)
{
	type = DRIVER;
	param[0] = DRIVER;
	param[1] = (unsigned)name;
	param[2] = flags;
	SYSCALL(OB_CREATE);
	handle = retval;
}
