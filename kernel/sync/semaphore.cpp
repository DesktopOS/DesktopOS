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

Semaphore* Kernel::CreateSemaphore(const std::string& name, int flags, CreateObjectMode createMode, int signaled)
{
	if (name == "")
	{
		if (createMode == OPEN_ONLY)
			throw NotFoundException();
		if (createMode != CREATE_ONLY && createMode != OPEN_OR_CREATE)
			throw InvalidParameterException();
		return new Semaphore(0, (flags & WAIT ? true : false), signaled);
	}

	Object* uncasted = Open(name.c_str());
	if (createMode == OPEN_OR_CREATE)
	{
		if (uncasted)
		{
			if (Semaphore* object = dynamic_cast<Semaphore*>(uncasted))
				return object;
			throw IncorrectTypeException();
		}
		return new Semaphore(name.c_str(), (flags & WAIT ? true : false), signaled);
	}
	else if (createMode == CREATE_ONLY)
	{
		if (uncasted)
			throw AlreadyExistsException();
		return new Semaphore(name.c_str(), (flags & WAIT ? true : false), signaled);
	}
	else if (createMode == OPEN_ONLY)
	{
		if (uncasted)
		{
			if (Semaphore* object = dynamic_cast<Semaphore*>(uncasted))
				return object;
			throw IncorrectTypeException();
		}
		throw NotFoundException();
	}
	else
	{
		throw InvalidParameterException();
	}
}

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
