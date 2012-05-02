/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* Scheduler
* Desktop Core Component
****************************************/

#include <debug.h>
#include <list>
#include <kernel.h>
#include <memory.h>
#include <process.h>
using namespace Kernel;
using namespace std;

int psNumTasks, psNextId, psQuantum;
bool psHasFirstTaskRun;
Thread* psCurrentThread;
Process* psCurrentProcess;
extern unsigned psNextHandle;
extern unsigned psNextElf;
Queue* psRunQueue[32];
TSS* tss;
extern unsigned keUptime;
extern int KeInterruptDisableCount;

unsigned Kernel::TimerHandler(unsigned stack)
{
	/*static TreeIterator* timers = new TreeIterator(Open("/System/Timers"));
	Timer* timer;

	if (psHasFirstTaskRun)
	{
		psCurrentThread->time++;
		psCurrentProcess->time++;
		keUptime++;
	}

	timers->Reset();
	while ((timer = (Timer*)timers->GetNextChild()))
		timer->DecrementTimeRemaining();

	if (psHasFirstTaskRun && (psCurrentThread->state == SLEEP || psCurrentThread->state == RUN) && --psQuantum > 0)
		return stack;

	__asm__ __volatile__("sti");*/
	return ScheduleThread(stack);
}

unsigned Kernel::ScheduleThread(unsigned stack)
{
	if (!GetInterruptStatus())
	{
		Panic("Interrupts disabled during thread scheduling", (void*)KeInterruptDisableCount);
	}

	Thread* thread;
	if (psHasFirstTaskRun)
		psCurrentThread->kernelStack = stack;
	psHasFirstTaskRun = true;
	psQuantum = 2;

	for (int i=31; i>=0; i--)
	{
		if (!psRunQueue[i]->IsEmpty())
		{
			thread = (Thread*)psRunQueue[i]->Dequeue();
			/*psCurrentThread = thread;
			if (psCurrentProcess && (psCurrentProcess != (Process*)thread->parent))
			{
				psCurrentProcess = (Process*)thread->parent;
				__asm__ __volatile__ ("mov %0,%%cr3": :"r"(psCurrentProcess->physPagedir));
			}
			else
				psCurrentProcess = (Process*)thread->parent;
			thread->state = RUN;
				tss->esp0 = thread->kernelStackTop;
			psRunQueue[i]->Enqueue(thread);*/
			return thread->kernelStack;
		}
	}
	Panic("System idle thread missing");
	return 0;
}

void Kernel::InitializeScheduler()
{
	psHasFirstTaskRun = false;
	psQuantum = 1;
	psCurrentThread = 0;
	psCurrentProcess = 0;
	psNextHandle = 1;
	psNextElf = 1;
	for (int i=0; i<32; i++)
		psRunQueue[i] = new Queue();
	tss = (TSS*)0xC0111000;
	tss->ss0 = 0x10;
	keUptime = 0;
}

void Kernel::StartKernelThread()
{
	psCurrentThread->start();
	EndThread();
}

void Kernel::StartUserThread()
{
	if (!psCurrentThread->start)
	{
		/*LoadExecutable(psCurrentProcess->args[0]);
		psCurrentThread->start = psCurrentProcess->elfInfo.entry;*/
	}

	DbgPrintf("Allocating stack");
	psCurrentThread->stack = (unsigned)AllocateUserVirtualMemory(8192) + 8180;
	if (psCurrentThread->stack == 8192)
		EndThread();
	tss->esp0 = psCurrentThread->kernelStack;
	if (psCurrentThread->userAddress)
	{
		unsigned* ptr = (unsigned*)(psCurrentThread->stack - 4);
		*ptr = (unsigned)psCurrentThread->userAddress;
	}
	DbgPrintf("Preparing to jump to usermode");
	__asm__ __volatile__ ("push $0x23\n"
							"push %0\n"
							"pushf\n"
							"push $0x1B\n"
							"push %1\n"
							"mov $0x23, %%eax\n"
							"mov %%eax, %%ds\n"
							"mov %%eax, %%es\n"
							"mov %%eax, %%fs\n"
							"mov %%eax, %%gs\n"
							"iret\n"
							: :"r"(psCurrentThread->userAddress ? psCurrentThread->stack-8 : psCurrentThread->stack),"r"(psCurrentThread->start));
}

int Kernel::EndThread()
{
	psCurrentThread->Terminate();
	return 0;
}

Thread* Kernel::GetCurrentThread()
{
	return psCurrentThread;
}

Process* Kernel::GetCurrentProcess()
{
	return psCurrentProcess;
}

unsigned Kernel::GetThreadCount()
{
	return psNumTasks;
}

void Kernel::Yield()
{
	__asm__ __volatile__("int $81");
}

void Kernel::AddThreadWaitForObject(Object* obj)
{
	/*Thread* thread = GetCurrentThread();
	thread->state = THREAD_WAIT;
	thread->objectWaits.push_back(obj);
	psRunQueue[thread->GetAbsolutePriority()]->FindAndDequeue(thread);*/
	Yield();
}

bool Kernel::ObRemoveThreadWaitForObject(Object* obj, int maxToRemove)
{
	/*TreeIterator processes(Open("/System/Processes"));
	TreeIterator threads(0);
	Process* p;
	Thread* t;
	Object* wait;
	int removed = 0;

	processes.Reset();
	while ((p = (Process*)processes.GetNextChild()))
	{
		threads.SetParent(p);
		while ((t = (Thread*)threads.GetNextChild()))
		{
			if (t->state == THREAD_WAIT)
			{
				for (list<Object*>::iterator itr = t->objectWaits.begin(); itr != t->objectWaits.end(); ++itr)
				{
					wait = *itr;
					if (wait == obj)
					{
						t->objectWaits.erase(itr);
						if (t->objectWaits.empty() || t->timeout == obj || !t->waitAll)
						{
							t->objectWaits.clear();
							t->state = SLEEP;
							t->waited = obj;
							removed++;
							psRunQueue[t->GetAbsolutePriority()]->Enqueue(t);
							if (maxToRemove > 0 && removed >= maxToRemove)
								return removed;
						}
						break;
					}
				}
			}
		}
	}
	return (removed > 0);*/
}

int Kernel::ObWaitForMultipleObjects(int num, Object* objs[], bool waitAll, int timeout)
{
	/*Thread* thread = GetCurrentThread();
	if (timeout == 0)
	{
		for (int i=0; i<num; i++)
		{
			if (objs[i]->wait)
				return i;
		}
		return NO_WAITS;
	}

	Timer* timer = 0;
	bool waits = false;
	for (int i=0; i<num; i++)
	{
		if (objs[i]->wait)
		{
			thread->objectWaits.push_back(objs[i]);
			waits = true;
		}
	}
	if (!waits)
		return NO_WAITS;

	thread->waitAll = waitAll;
	if (timeout != -1)
	{
		char name[64];
		char buf[32];
		CopyString(name, "/System/Timers/Thread ", 64);
		ToString(thread->GetID(), buf);
		ConcatenateString(name, buf, 64);

		if (!(timer = (Timer*)Open(name)))
			timer = CreateTimer(name, 0, CREATE_ONLY, timeout);
		else
			timer->SetTime(timeout);
		thread->objectWaits.push_back(timer);
		thread->timeout = timer;
	}

	thread->state = THREAD_WAIT;
	psRunQueue[thread->GetAbsolutePriority()]->FindAndDequeue(thread);
	Yield();
	thread->waitAll = true;
	thread->timeout = 0;
	if (timeout != -1 && thread->waited == timer)
		return WAIT_TIMED_OUT;
	for (int i=0; i<num; i++)
	{
		if (objs[i] == thread->waited)
			return i;
	}
	return NO_WAITS;*/
}
