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
using namespace Kernel::Process;

CircularLinkedList psTasks;
int psNumTasks, psNextId, psQuantum;
bool psHasFirstTaskRun;
Thread* psCurrentThread;
extern LinkedList psTimers;

unsigned ScheduleNext(unsigned stack)
{
	Thread* thread;
	Timer* timer;
	Object* wait;

	while (timer = (Timer*)psTimers.CurrentItem())
	{
		timer->DecrementTimeRemaining();
		if (!timer->GetTimeRemaining())
		{
			for (int i=0; i<psNumTasks; i++)
			{
				thread = (Thread*)psTasks.NextItem();
				if (thread->state == WAITING)
				{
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
			psTimers.RemoveItem();
		}
		else
			psTimers.Next();
	}
	psTimers.Reset();

	if (psHasFirstTaskRun)
	{
		if (--psQuantum > 0)
			return stack;
		psCurrentThread->stack = stack;
	}
	else
		psHasFirstTaskRun = true;
	psQuantum = 2;

	while (true)
	{
		thread = (Thread*)psTasks.NextItem();
		if (thread->state == TERMINATE && thread->id)
		{
			psTasks.RemoveItem();
			psNumTasks--;
		}
		else if (thread->state == SLEEP)
		{
			psCurrentThread = thread;
			return thread->stack;
		}
	}
}

void Process::InitializeScheduler()
{
	psNumTasks = psNextId = 0;
	psHasFirstTaskRun = false;
	psQuantum = 0;
	psCurrentThread = 0;
}

void Process::CreateThread(void (*address)(), Priority priority)
{
	Thread* thread = new Thread;
	thread->stack = (unsigned long)Memory::Allocate(4096) + 4096;
	thread->id = psNextId;
	thread->start = address;
	thread->state = SLEEP;
	thread->priority = priority;
	thread->objectWaits = new LinkedList();
	__asm__ __volatile__ ("mov %%esp, %%eax\n"
						  "mov %%ebp, %%ebx\n"
						  "mov %1, %%esp\n"
						  "mov %%esp, %%ebp\n"
						  "pushf\n"
						  "push %%cs\n"
						  "push %2\n"
						  "pusha\n"
						  "mov %%esp, %0\n"
						  "mov %%eax, %%esp\n"
						  "mov %%ebx, %%ebp": "=r"(thread->stack):"r"(thread->stack),"r"(Process::StartThread) :"eax","ebx");
	psTasks.AddItem((ListItem*)thread);
	psNumTasks++;
	psNextId++;
}

void Process::StartThread()
{
	psCurrentThread->start();
	if (EndThread() == STATUS_CANNOT_TERMINATE_IDLE_THREAD)
		while (true);
}

int Process::EndThread()
{
	if (!psCurrentThread->id)
		return STATUS_CANNOT_TERMINATE_IDLE_THREAD;
	psCurrentThread->state = TERMINATE;
	while (true);
}

Thread* Process::GetCurrentThread()
{
	return psCurrentThread;
}

unsigned Process::GetThreadCount()
{
	return psNumTasks;
}

void Process::Yield()
{
	psQuantum = 1;
	__asm__ __volatile__ ("int $32");
}

void Process::SetThreadState(State state)
{
	psCurrentThread->state = state;
}

void Process::AddThreadWaitForObject(Object* obj)
{
	psCurrentThread->objectWaits->AddItem(obj);
}
