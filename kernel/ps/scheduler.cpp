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

LinkedList psTasks;
int psNumTasks, psNextId;
bool psHasFirstTaskRun;

unsigned ScheduleNext()
{
	Thread* thread = (Thread*)psTasks.CurrentItem();
	if (psHasFirstTaskRun)
	{
		__asm__ __volatile__ ("mov %%esp, %0": "=r"(thread->stack));
		thread->stack += 16;
	}
	else
		psHasFirstTaskRun = true;
	while (true)
	{
		thread = (Thread*)psTasks.NextItem();
		if (thread->state == PS_TERMINATE && thread->id)
		{
			psTasks.RemoveItem();
			psNumTasks--;
		}
		else
			break;
	}
	return thread->stack;
}

void Process::InitializeScheduler()
{
	psNumTasks = psNextId = 0;
	psHasFirstTaskRun = false;
}

void Process::CreateThread(void (*address)())
{
	Thread* thread = new Thread;
	thread->stack = (unsigned long)Memory::Allocate(4096) + 4096;
	thread->id = psNextId;
	thread->start = address;
	thread->state = PS_SLEEP;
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
	Thread* t = GetCurrentThread();
	t->start();
	if (EndThread() == STATUS_CANNOT_TERMINATE_IDLE_THREAD)
		while (true);
}

int Process::EndThread()
{
	Thread* t = GetCurrentThread();
	if (!t->id)
		return STATUS_CANNOT_TERMINATE_IDLE_THREAD;
	t->state = PS_TERMINATE;
	while (true);
}

Thread* Process::GetCurrentThread()
{
	return (Thread*)psTasks.CurrentItem();
}

unsigned Process::GetThreadCount()
{
	return psNumTasks;
}

void Process::Yield()
{
	__asm__ __volatile__ ("int $32");
}
