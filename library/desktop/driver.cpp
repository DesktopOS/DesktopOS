/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Driver object
* Desktop Core Library
****************************************/

#include <desktop.h>
using namespace Desktop;

extern unsigned long param[8];
extern unsigned long retval;

Driver::Driver(char* name)
{
	type = DRIVER;
	param[0] = DRIVER;
	param[1] = (unsigned)name;
	SYSCALL(OB_CREATE);
	handle = retval;
}
