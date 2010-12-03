/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* Event object
* Desktop Core Component
****************************************/

#include <exceptions.h>
#include <sync.h>
using namespace Kernel;

Event* Kernel::CreateEvent(const std::string& name, int flags, CreateObjectMode createMode, bool status)
{
	if (name == "")
	{
		if (createMode == OPEN_ONLY)
			throw NotFoundException();
		if (createMode != CREATE_ONLY && createMode != OPEN_OR_CREATE)
			throw InvalidParameterException();
		return new Event(0, (flags & WAIT ? true : false), status);
	}

	Object* uncasted = Open(name.c_str());
	if (createMode == OPEN_OR_CREATE)
	{
		if (uncasted)
		{
			if (Event* object = dynamic_cast<Event*>(uncasted))
				return object;
			throw IncorrectTypeException();
		}
		return new Event(name.c_str(), (flags & WAIT ? true : false), status);
	}
	else if (createMode == CREATE_ONLY)
	{
		if (uncasted)
			throw AlreadyExistsException();
		return new Event(name.c_str(), (flags & WAIT ? true : false), status);
	}
	else if (createMode == OPEN_ONLY)
	{
		if (uncasted)
		{
			if (Event* object = dynamic_cast<Event*>(uncasted))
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

Event::Event(const char* path, bool wait, bool status)
: Object(path)
{
	type = EVENT;
	canHaveChildren = false;
	this->status = status;
	if (!status)
		this->wait = true;
	if (wait)
		Wait();
}

bool Event::GetStatus()
{
	return status;
}

void Event::Pulse()
{
	SetStatus(true);
	SetStatus(false);
}

void Event::SetStatus(bool status)
{
	this->status = status;
	if (status)
	{
		wait = false;
		ObRemoveThreadWaitForObject(this);
	}
	else
		wait = true;
}
