/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Process Management
* Desktop Core Component
****************************************/

#ifndef PS_H_131F17E
#define PS_H_131F17E

#include <rtl.h>
#define PS_TERMINATE -1
#define PS_SLEEP -2

extern "C" unsigned ScheduleNext();

namespace Kernel
{
	class Thread : ListItem
	{
	public:
		unsigned stack;
		unsigned id;
		void (*start)();
		int priority;
		int state;
	};

	namespace Process
	{
		void CreateThread(void(*address)());
		void StartThread();
		int EndThread();
		Thread* GetCurrentThread();
		unsigned GetThreadCount();
		void InitializeScheduler();
		unsigned ScheduleNext();
		void Yield();
	}
}

#endif
