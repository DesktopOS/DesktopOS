/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Event object
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;
using namespace Kernel::Ps;

Event::Event(char* path, bool wait, bool status)
{
	type = EVENT;
	this->status = status;
	if (!status)
		this->wait = true;
	RtlCopyString(name, path, 1024);
	SetError(Create());
	if (GetError() != OK)
		return;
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
		RemoveThreadWaitForObject(this);
	else
		wait = true;
}
