/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2008 Andrew Harper
* 
* Executive functions
* Desktop Core Component
****************************************/

#ifndef EX_H_13218A1
#define EX_H_13218A1

#include <driver.h>
#include <ob.h>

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

	DriverExport
	{
		Status ExReleaseSemaphore(unsigned handle);
	}
}

#endif
