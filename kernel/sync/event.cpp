/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* Event object
* Desktop Core Component
****************************************/

#include <exceptions.h>
#include <sync.h>
using namespace Kernel;

EventRAII Event::Create(const std::string& name, int flags, CreateObjectMode createMode)
{

}

Event::Event(int flags)
: Object(0)
{
	/*canHaveChildren = false;
	this->status = status;
	if (!status)
		this->wait = true;
	if (wait)
		Wait();*/
}

bool Event::GetStatus()
{
	return m_status;
}

void Event::Pulse()
{
	SetStatus(true);
	SetStatus(false);
}

void Event::SetStatus(bool status)
{
	/*this->status = status;
	if (status)
	{
		wait = false;
		ObRemoveThreadWaitForObject(this);
	}
	else
		wait = true;*/
}
