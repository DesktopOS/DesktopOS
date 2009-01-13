/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* Executive subsystem
* Desktop Core Component
****************************************/

#include <sync.h>
using namespace Kernel;

Status Kernel::ReleaseSemaphore(unsigned handle)
{
	Semaphore* s;
	if ((s = (Semaphore*)GetObjectFromHandle(handle)) && s->type == SEMAPHORE)
		return s->Release();
	return STATUS_INVALID_HANDLE;
}
