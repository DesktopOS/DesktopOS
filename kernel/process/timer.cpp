/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* Timer
* Desktop Core Component
****************************************/

#include <exceptions.h>
#include <io.h>
#include <process.h>
#include <runtime.h>
using namespace Kernel;

Timer* Kernel::CreateTimer(const std::string& name, int flags, CreateObjectMode::Enum createMode, unsigned time)
{
	/*if (name == "")
	{
		if (createMode == OPEN_ONLY)
			throw NotFoundException();
		if (createMode != CREATE_ONLY && createMode != OPEN_OR_CREATE)
			throw InvalidParameterException();
		return new Timer(0, time, (flags & WAIT ? true : false));
	}

	Object* uncasted = Open(name.c_str());
	if (createMode == OPEN_OR_CREATE)
	{
		if (uncasted)
		{
			if (Timer* object = dynamic_cast<Timer*>(uncasted))
				return object;
			throw IncorrectTypeException();
		}
		return new Timer(name.c_str(), time, (flags & WAIT ? true : false));
	}
	else if (createMode == CREATE_ONLY)
	{
		if (uncasted)
			throw AlreadyExistsException();
		return new Timer(name.c_str(), time, (flags & WAIT ? true : false));
	}
	else if (createMode == OPEN_ONLY)
	{
		if (uncasted)
		{
			if (Timer* object = dynamic_cast<Timer*>(uncasted))
				return object;
			throw IncorrectTypeException();
		}
		throw NotFoundException();
	}
	else
	{
		throw InvalidParameterException();
	}*/
}

Timer::Timer(const char* name, unsigned time, bool wait)
: Object(0)
{
	/*canHaveChildren = false;
	this->time = time / 10;
	if (time)
		this->wait = true;
	if (wait)
		Wait();*/
}

Status Timer::Create()
{
	//Object::Create();
	return WAIT_FOR_OBJECT;
}

void Timer::DecrementTimeRemaining()
{
	/*if (time > 0)
		time--;
	if (!time)
	{
		wait = false;
		ObRemoveThreadWaitForObject(this);
	}*/
}

unsigned Timer::GetTimeRemainingFromHandle(unsigned handle)
{
	Timer* t;
	if ((t = (Timer*)GetObjectFromHandle(handle)) && dynamic_cast<Timer*>(t))
		return t->GetTimeRemaining();
	return 0;
}

unsigned Timer::GetTimeRemaining()
{
	return time * 10;
}

void Kernel::Sleep(unsigned time)
{
	/*char name[64];
	char buf[32];
	Timer* timer;
	CopyString(name, "/System/Timers/Thread ", 64);
	ToString(GetCurrentThread()->GetID(), buf);
	ConcatenateString(name, buf, 64);

	if (!(timer = (Timer*)Open(name)))
		timer = CreateTimer(name, 0, CREATE_ONLY, time);
	else
		timer->SetTime(time);
	timer->Wait();*/
}

void Timer::SetTime(unsigned time)
{
	/*this->time = time / 10;
	if (time)
		wait = true;*/
}
