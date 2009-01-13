/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
* 
* Semaphore synchronization object
* Desktop Core Library
****************************************/

#include <desktop.h>
using namespace Desktop;

extern unsigned long param[8];
extern unsigned long retval;

Semaphore::Semaphore(unsigned handle)
: Object(handle)
{
	type = SEMAPHORE;
}

Semaphore::Semaphore(const char* name, bool wait, int signaled)
{
	type = SEMAPHORE;
	param[0] = SEMAPHORE;
	param[1] = (unsigned)name;
	param[2] = wait;
	param[3] = signaled;
	SYSCALL(OB_CREATE);
	handle = retval;
}

Status Semaphore::Release()
{
	param[0] = handle;
	SYSCALL(SEMAPHORE_RELEASE);
	return (Status)retval;
}
