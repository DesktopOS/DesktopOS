/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Timer object
* Desktop Core Library
****************************************/

#include <desktop.h>
using namespace Desktop;

extern unsigned long param[8];
extern unsigned long retval;

Timer::Timer(unsigned handle)
: Object(handle)
{
	type = TIMER;
}

Timer::Timer(const char* name, unsigned time, bool wait)
{
	type = TIMER;
	param[0] = TIMER;
	param[1] = (unsigned)name;
	param[2] = time;
	param[3] = wait;
	SYSCALL(OB_CREATE);
	handle = retval;
}

unsigned Timer::GetTimeRemaining()
{
	param[0] = handle;
	SYSCALL(TIMER_GET_TIME_REMAINING);
	return retval;
}
