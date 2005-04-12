/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Scheduler
* Desktop Core Component
****************************************/

#include <ps.h>
#include <mm.h>
#include <io.h>
#include <rtl.h>
#include <debug.h>
#include <const.h>
using namespace Kernel;
using namespace Kernel::Ps;

int psNumTasks, psNextId, psQuantum;
bool psHasFirstTaskRun;
Thread* psCurrentThread;
Process* psCurrentProcess;
extern unsigned psNextHandle;
TSS* tss;

unsigned ScheduleNext(unsigned stack)
{
	static TreeIterator* timers = new TreeIterator(Ob::Open("/Timers"));
	static TreeIterator* timerTasks = new TreeIterator(Ob::Open("/Processes"));
	static TreeIterator* timerThreads = new TreeIterator(0);
	static TreeIterator* tasks = new TreeIterator(Ob::Open("/Processes"));
	static TreeIterator* taskThreads = new TreeIterator(0);
	Thread* thread = 0;
	Process* process = 0;
	Timer* timer;
	Object* wait;
	Object* parent;

	timers->Reset();
	while (timer = (Timer*)timers->GetNextChild())
	{
		timer->DecrementTimeRemaining();
		if (timer->GetTimeRemaining() == 0)
		{
			timerTasks->Reset();
			while (process = (Process*)timerTasks->GetNextChild())
			{
				timerThreads->SetParent(process);
				while (thread = (Thread*)timerThreads->GetNextChild())
				{
					if (thread->state == WAIT)
					{
						thread->objectWaits->Reset();
						while (wait = (Object*)thread->objectWaits->CurrentItem())
						{
							if (wait == timer)
							{
								thread->objectWaits->RemoveItem();
								thread->objectWaits->Reset();
								if (!thread->objectWaits->CurrentItem())
								{
									thread->state = SLEEP;
									break;
								}
							}
							thread->objectWaits->Next();
						}
						thread->objectWaits->Reset();
					}
				}
			}
		}
	}

	if (psHasFirstTaskRun)
	{
		if (--psQuantum > 0)
			return stack;
		psCurrentThread->kernelStack = stack;
	}
	else
	{
		psHasFirstTaskRun = true;
	}
	psQuantum = 2;
	
	while (process = (Process*)tasks->GetNextChild(true))
	{
		while (thread = (Thread*)process->threads->GetNextChild(true))
		{
			if (thread->state == TERMINATE)
			{
				parent = (Object*)thread->GetParent();
				Ob::Delete(thread);
				if (!parent->GetChild())
					Ob::Delete(parent);
			}
			else if ((thread->state == SLEEP || thread->state == RUN))// && (thread->priority >= psCurrentThread->priority || (psCurrentThread->state != SLEEP && psCurrentThread->state != RUN)))
			{
				psCurrentThread = thread;
				psCurrentProcess = process;
				thread->state = RUN;
				return thread->kernelStack;
			}
		}
	}
}

void Ps::InitializeScheduler()
{
	psHasFirstTaskRun = false;
	psQuantum = 0;
	psCurrentThread = 0;
	psNextHandle = 0;
	tss = (TSS*)0xC0102100;
	//tss->ss0 = 0x10;
}

void Ps::StartThread()
{
	psCurrentThread->start();
	if (EndThread() == STATUS_CANNOT_TERMINATE_IDLE_THREAD)
		while (true);
}

int Ps::EndThread()
{
	if (psCurrentThread->GetID() == 0)
		return STATUS_CANNOT_TERMINATE_IDLE_THREAD;
	psCurrentThread->state = TERMINATE;
	while (true);
}

Thread* Ps::GetCurrentThread()
{
	return psCurrentThread;
}

Process* Ps::GetCurrentProcess()
{
	return psCurrentProcess;
}

unsigned Ps::GetThreadCount()
{
	return psNumTasks;
}

void Ps::Yield()
{
	psQuantum = 1;
	__asm__ __volatile__ ("int $32");
}

void Ps::AddThreadWaitForObject(Object* obj)
{
	psCurrentThread->objectWaits->AddItem(obj);
}
