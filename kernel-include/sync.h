/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* Synchronization functions and events
* Desktop Core Component
****************************************/

#ifndef EX_H_13218A1
#define EX_H_13218A1

#include <exceptions.h>
#include <object.h>

namespace Kernel
{
	class Event : public Object
	{
	public:
		Event(const char* name, bool wait = false, bool status = 0);
		bool GetStatus();
		void Pulse();
		void SetStatus(bool status);

		bool status;
	};

	class Semaphore : public Object
	{
	public:
		Semaphore();
		Semaphore(const char* name, bool wait = false, int signaled = 1);
		Status Release();
		Status Wait();

		int signaled;
	};

	Event* CreateEvent(const std::string& name = "",
                       int flags = 0,
                       CreateObjectMode::Enum createMode = CreateObjectMode::CreateOnly,
                       bool status = false);

	Semaphore* CreateSemaphore(const std::string& name = "",
                               int flags = 0,
                               CreateObjectMode::Enum createMode = CreateObjectMode::CreateOnly,
                               int signaled = 1);

	Status ReleaseSemaphore(unsigned handle);
}

#endif
