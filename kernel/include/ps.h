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
			TERMINATE, SLEEP, WAIT, RUN, SUSPEND
		};

		enum Priority
		{
			IDLE = 0, VeryLow = 1, Low = 2, LowMedium = 3, MEDIUM = 4, MediumHigh = 5, High = 6, VeryHigh = 7
		};
	}

	class Thread : public Object
	{
	public:
		Thread(void(*address)(), Process::Priority priority = Process::MEDIUM);
		Status Create();
		Status SetState(Process::State state);
		Status Suspend();
		Status Resume();

		unsigned stack;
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
		void SetTime(unsigned);
	private:
		unsigned time;
	};

	namespace Process
	{
		void StartThread();
		int EndThread();
		Thread* GetCurrentThread();
		unsigned GetThreadCount();
		void InitializeScheduler();
		void Yield();
		void AddThreadWaitForObject(Object*);
		void Sleep(unsigned);
	}
}

#endif
