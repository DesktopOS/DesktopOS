/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2008 Andrew Harper
* 
* Executive subsystem
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

Status Kernel::ExReleaseSemaphore(unsigned handle)
{
	Semaphore* s;
	if ((s = (Semaphore*)GetObjectFromHandle(handle)) && s->type == SEMAPHORE)
		return s->Release();
	return STATUS_INVALID_HANDLE;
}
