/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Semaphore Synchronization Object
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

Semaphore::Semaphore()
: Object()
{
	type = SEMAPHORE;
	canHaveChildren = false;
	this->wait = false;
	signaled = 0;
}

Semaphore::Semaphore(const char* path, bool wait)
: Object(path)
{
	type = SEMAPHORE;
	canHaveChildren = false;
	this->wait = wait;
	if (wait)
		signaled = 1;
	else
		signaled = 0;
}

Status Semaphore::Wait()
{
	bool intr = IoGetInterruptStatus();
	IoSetInterruptStatus(false);
	if (!signaled)
	{
		wait = true;
		signaled++;
		IoSetInterruptStatus(intr);
		return OK;
	}
	else
	{
		signaled++;
		Object::Wait();
		IoSetInterruptStatus(intr);
		return OK;
	}
}

Status Mutex::Release()
{
	bool intr = IoGetInterruptStatus();
	IoSetInterruptStatus(false);
	if (wait)
	{
		signaled--;
		if (!signaled)
			wait = false;
		ObRemoveThreadWaitForObject(this, 1);
	}
	IoSetInterruptStatus(intr);
	return OK;
}
