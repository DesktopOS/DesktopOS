/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Mutex
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

Mutex::Mutex(const char* path, bool wait)
: Object(path)
{
	type = MUTEX;
	canHaveChildren = false;
	this->wait = wait;
}

Status Mutex::Wait()
{
	IoDisableInterrupts();
	if (!wait)
	{
		wait = true;
		IoEnableInterrupts();
		return OK;
	}
	Object::Wait();
	return OK;
}

Status Mutex::Release()
{
	if (wait)
	{
		wait = false;
		ObRemoveThreadWaitForObject(this, 1);
	}
	return OK;
}
