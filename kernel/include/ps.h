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

extern "C" unsigned ScheduleNext();

namespace Kernel
{
	namespace Process
	{
		typedef struct
		{
			unsigned long esp;
			unsigned long id;
			int priority;
			char name[256];
		} ProcessInfo;

		void CreateThread(void(*address)());
		void InitializeScheduler();
		unsigned ScheduleNext();
	}
}

#endif
