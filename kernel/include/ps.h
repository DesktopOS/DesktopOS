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
#include <ob.h>

extern "C" unsigned ScheduleNext(unsigned);

namespace Kernel
{
	namespace Process
	{
		enum State
		{
			TERMINATE, SLEEP, WAITING
		};

		enum Priority
		{
			Idle = 0, VeryLow = 1, Low = 2, LowMedium = 3, Medium = 4, MediumHigh = 5, High = 6, VeryHigh = 7
		};
	}

	class Thread : ListItem
	{
	public:
		unsigned stack;
		unsigned id;
		void (*start)();
		Process::Priority priority;
		Process::State state;
		LinkedList* objectWaits;
	};

	class Timer : public Object
	{
	public:
		Timer(char*, unsigned);
		Status Create();
		Status Wait();
		void DecrementTimeRemaining();
		unsigned GetTimeRemaining();
	private:
		unsigned time;
	};

	namespace Process
	{
		void CreateThread(void(*address)(), Priority priority = Medium);
		void StartThread();
		int EndThread();
		Thread* GetCurrentThread();
		unsigned GetThreadCount();
		void InitializeScheduler();
		void Yield();
		void AddTimer(Timer*);
		void SetThreadState(State);
		void AddThreadWaitForObject(Object*);
		void Sleep(unsigned);
	}
}

#endif
