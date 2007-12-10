/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Timer
* Desktop Core Component
****************************************/

#include <ps.h>
#include <io.h>
using namespace Kernel;
using namespace Kernel::Ps;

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
	if ((t = (Timer*)Ob::GetObjectFromHandle(handle)) && t->type == TIMER)
		return t->GetTimeRemaining();
	return 0;
}

unsigned Timer::GetTimeRemaining()
{
	return time * 10;
}

void Kernel::Ps::Sleep(unsigned time)
{
	char name[64];
	char buf[32];
	Timer* timer;
	RtlCopyString(name, "/System/Timers/Thread ", 64);
	Runtime::ToString(GetCurrentThread()->GetID(), buf);
	RtlConcatenateString(name, buf, 64);

	if (!(timer = (Timer*)Ob::Open(name, DONT_WAIT)))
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
