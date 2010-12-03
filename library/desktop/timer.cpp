/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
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

Timer::Timer(const Timer& rhs)
: Object(rhs)
{
}

unsigned Timer::GetTimeRemaining()
{
	param[0] = handle;
	SYSCALL(TIMER_GET_TIME_REMAINING);
	return retval;
}
