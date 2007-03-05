/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Event object
* Desktop Core Library
****************************************/

#include <desktop.h>
using namespace Desktop;

extern unsigned long param[8];
extern unsigned long retval;

Event::Event(unsigned handle)
: Object(handle)
{
	type = EVENT;
}

Event::Event(const char* name, bool wait, bool status)
{
	type = EVENT;
	param[0] = EVENT;
	param[1] = (unsigned)name;
	param[2] = wait;
	param[3] = status;
	SYSCALL(OB_CREATE);
	handle = retval;
}

bool Event::GetStatus()
{
	param[0] = handle;
	SYSCALL(EVENT_GET_STATUS);
	return retval;
}

void Event::Pulse()
{
	param[0] = handle;
	SYSCALL(EVENT_PULSE);
}

void Event::SetStatus(bool status)
{
	param[0] = handle;
	param[1] = status;
	SYSCALL(EVENT_SET_STATUS);
}
