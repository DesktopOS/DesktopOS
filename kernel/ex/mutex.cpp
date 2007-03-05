/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Mutual Exclusion Lock
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

Mutex::Mutex()
: Object()
{
	type = MUTEX;
	canHaveChildren = false;
	this->wait = false;
	signaled = 0;
}

Mutex::Mutex(const char* path, bool wait)
: Object(path)
{
	type = MUTEX;
	canHaveChildren = false;
	this->wait = wait;
	if (wait)
		signaled = 1;
	else
		signaled = 0;
}

Status Mutex::Wait()
{
	IoDisableInterrupts();
	if (!signaled)
	{
		wait = true;
		signaled++;
		IoEnableInterrupts();
		return OK;
	}
	else
	{
		signaled++;
		Object::Wait();
		return OK;
	}
}

Status Mutex::Release()
{
	if (wait)
	{
		signaled--;
		if (!signaled)
			wait = false;
		ObRemoveThreadWaitForObject(this, 1);
	}
	return OK;
}
