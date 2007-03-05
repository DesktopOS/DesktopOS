/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Executive subsystem
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

Status Kernel::ExReleaseMutex(unsigned handle)
{
	Mutex* m;
	if ((m = (Mutex*)Ob::GetObjectFromHandle(handle)) && m->type == MUTEX)
		return m->Release();
	return INVALID_HANDLE;
}
