/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Timer
* Desktop Core Component
****************************************/

#include <ps.h>
using namespace Kernel;
using namespace Kernel::Process;

LinkedList psTimers;

Timer::Timer(char* name, unsigned time)
: Object(name)
{
	this->time = time / 10;
}

Status Timer::Create()
{
	Object::Create();
	//wait = true;
	return WaitForObject;
}

Status Timer::Wait()
{
	AddTimer(this);
	AddThreadWaitForObject(this);
	Object::Wait();
	return Ok;
}

void Timer::DecrementTimeRemaining()
{
	if (time > 0)
		time--;
}

unsigned Timer::GetTimeRemaining()
{
	return time;
}

void Kernel::Process::AddTimer(Timer* timer)
{
	psTimers.AddItem(timer);
}

void Kernel::Process::Sleep(unsigned time)
{
	static unsigned timerId = 0;
	char name[64];
	char buf[32];
	Runtime::CopyString(name, "/Timers/Thread ");
	Runtime::ToString(GetCurrentThread()->id, buf);
	Runtime::CopyString(name, buf);
	Runtime::CopyString(name, " - ");
	Runtime::ToString(timerId++, buf);
	Runtime::CopyString(name, buf);
	Timer* timer = new Timer(name, time);
	timer->Wait();
}
