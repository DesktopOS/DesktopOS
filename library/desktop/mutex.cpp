/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Mutex object
* Desktop Core Library
****************************************/

#include <desktop.h>
using namespace Desktop;

extern unsigned long param[8];
extern unsigned long retval;

Mutex::Mutex(unsigned handle)
: Object(handle)
{
	type = MUTEX;
}

Mutex::Mutex(const char* name, bool wait)
{
	type = MUTEX;
	param[0] = MUTEX;
	param[1] = (unsigned)name;
	param[2] = wait;
	SYSCALL(OB_CREATE);
	handle = retval;
}

Status Mutex::Release()
{
	param[0] = handle;
	SYSCALL(MUTEX_RELEASE);
	return (Status)retval;
}
