/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Timer
* Desktop Core Component
****************************************/

#include <ps.h>
#include <io.h>
using namespace Kernel;
using namespace Kernel::Ps;

Timer::Timer(char* name, unsigned time, bool wait)
: Object(name)
{
	this->time = time / 10;
	if (time)
		this->wait = true;
	if (wait)
		Wait();
}

Status Timer::Create()
{
	Object::Create();
	return WaitForObject;
}

Status Timer::Wait()
{
	AddThreadWaitForObject(this);
	Object::Wait();
	return OK;
}

void Timer::DecrementTimeRemaining()
{
	if (time > 0)
		time--;
	if (!time)
		wait = false;
}

unsigned Timer::GetTimeRemaining()
{
	return time;
}

void Kernel::Ps::Sleep(unsigned time)
{
	char name[64];
	char buf[32];
	Timer* timer;
	Runtime::CopyString(name, "/Timers/Thread ");
	Runtime::ToString(GetCurrentThread()->GetID(), buf);
	Runtime::ConcatenateString(name, buf);

	if (!(timer = (Timer*)Ob::Open(name, false)))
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
