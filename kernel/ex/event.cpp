/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2008 Andrew Harper
* 
* Event object
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;
using namespace Kernel::Ps;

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
