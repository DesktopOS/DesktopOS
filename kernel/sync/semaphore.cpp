/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* Semaphore Synchronization Object
* Desktop Core Component
****************************************/

#include <io.h>
#include <sync.h>
using namespace Kernel;

Semaphore::Semaphore()
: Object()
{
	type = SEMAPHORE;
	canHaveChildren = false;
	wait = false;
	signaled = 1;
}

Semaphore::Semaphore(const char* path, bool wait, int signaled)
: Object(path)
{
	type = SEMAPHORE;
	canHaveChildren = false;
	this->signaled = signaled;
	if (wait)
		Wait();
}

Status Semaphore::Wait()
{
	bool intr = GetInterruptStatus();
	SetInterruptStatus(false);
	signaled--;
	if (signaled <= 0)
	{
		this->wait = true;
	}
	if (signaled < 0)
	{
		Object::Wait();
	}
	SetInterruptStatus(intr);
	return STATUS_OK;
}

Status Semaphore::Release()
{
	bool intr = GetInterruptStatus();
	SetInterruptStatus(false);
	signaled++;
	if (signaled > 0)
	{
		this->wait = false;
	}
	if (signaled <= 0)
	{
		ObRemoveThreadWaitForObject(this, 1);
	}
	SetInterruptStatus(intr);
	return STATUS_OK;
}
