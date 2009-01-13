/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* Timer
* Desktop Core Component
****************************************/

#include <io.h>
#include <process.h>
#include <runtime.h>
using namespace Kernel;

Timer::Timer(const char* name, unsigned time, bool wait)
: Object(name)
{
	type = TIMER;
	canHaveChildren = false;
	this->time = time / 10;
	if (time)
		this->wait = true;
	if (wait)
		Wait();
}

Status Timer::Create()
{
	Object::Create();
	return WAIT_FOR_OBJECT;
}

void Timer::DecrementTimeRemaining()
{
	if (time > 0)
		time--;
	if (!time)
	{
		wait = false;
		ObRemoveThreadWaitForObject(this);
	}
}

unsigned Timer::GetTimeRemainingFromHandle(unsigned handle)
{
	Timer* t;
	if ((t = (Timer*)GetObjectFromHandle(handle)) && t->type == TIMER)
		return t->GetTimeRemaining();
	return 0;
}

unsigned Timer::GetTimeRemaining()
{
	return time * 10;
}

void Kernel::Sleep(unsigned time)
{
	char name[64];
	char buf[32];
	Timer* timer;
	CopyString(name, "/System/Timers/Thread ", 64);
	ToString(GetCurrentThread()->GetID(), buf);
	ConcatenateString(name, buf, 64);

	if (!(timer = (Timer*)Open(name)))
		timer = new Timer(name, time, false);
	else
		timer->SetTime(time);
	timer->Wait();
}

void Timer::SetTime(unsigned time)
{
	this->time = time / 10;
	if (time)
		wait = true;
}
