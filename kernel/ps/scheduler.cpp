/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Scheduler
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;
using namespace Kernel::Ps;

int psNumTasks, psNextId, psQuantum;
bool psHasFirstTaskRun;
Thread* psCurrentThread;
Process* psCurrentProcess;
extern unsigned psNextHandle;
extern unsigned psNextElf;
Queue* psRunQueue[32];
TSS* tss;
extern unsigned keUptime;

unsigned TimerHandler(unsigned stack)
{
	static TreeIterator* timers = new TreeIterator(Ob::Open("/System/Timers"));
	static TreeIterator* timerTasks = new TreeIterator(Ob::Open("/System/Processes"));
	static TreeIterator* timerThreads = new TreeIterator(0);
	Thread* thread = 0;
	Process* process = 0;
	Timer* timer;
	Object* wait;

	if (psHasFirstTaskRun)
	{
		psCurrentThread->time++;
		psCurrentProcess->time++;
		keUptime++;
	}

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
									psRunQueue[thread->GetAbsolutePriority()]->Enqueue(thread);
									break;
								}
								else
								{
									if (!thread->waitAll)
									{
										thread->objectWaits->current = thread->objectWaits->head = 0;
										thread->state = SLEEP;
										psRunQueue[thread->GetAbsolutePriority()]->Enqueue(thread);
										break;
									}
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

	if (psHasFirstTaskRun && (psCurrentThread->state == SLEEP || psCurrentThread->state == RUN) && --psQuantum > 0)
		return stack;
	return ScheduleThread(stack);
}

unsigned ScheduleThread(unsigned stack)
{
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
			psCurrentThread = thread;
			if (psCurrentProcess && (psCurrentProcess != (Process*)thread->parent))
			{
				psCurrentProcess = (Process*)thread->parent;
				__asm__ __volatile__ ("mov %0,%%cr3": :"r"(psCurrentProcess->physPagedir));
			}
			else
				psCurrentProcess = (Process*)thread->parent;
			thread->state = RUN;
				tss->esp0 = thread->kernelStackTop;
			psRunQueue[i]->Enqueue(thread);
			return thread->kernelStack;
		}
	}
	Panic("System idle thread missing");
}

void Ps::InitializeScheduler()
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

void Ps::StartKernelThread()
{
	psCurrentThread->start();
	EndThread();
}

void Ps::StartUserThread()
{
	if (!psCurrentProcess->elfInfo && (LoadLibrary("", PROGRAM) == INVALID_IMAGE))
		EndThread();

	psCurrentThread->stack = (unsigned)Memory::AllocateVirtualMemory(8192) + 8192;
	if (psCurrentThread->stack == 8192)
		EndThread();
	tss->esp0 = psCurrentThread->kernelStack;
	if (psCurrentThread->userAddress)
	{
		unsigned* ptr = (unsigned*)(psCurrentThread->stack - 4);
		*ptr = (unsigned)psCurrentThread->userAddress;
	}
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

int Ps::EndThread()
{
	psCurrentThread->Terminate();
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
	psQuantum = 2;
	__asm__ __volatile__ ("int $81");
}

void Kernel::PsAddThreadWaitForObject(Object* obj)
{
	Thread* thread = Ps::GetCurrentThread();
	thread->objectWaits->AddItem(obj);
	thread->state = Ps::WAIT;
	psRunQueue[thread->GetAbsolutePriority()]->FindAndDequeue(thread);
	Ps::Yield();
}

void Ps::RemoveThreadWaitForObject(Object* obj)
{
	static TreeIterator* processes = new TreeIterator(Ob::Open("/System/Processes"));
	static TreeIterator* threads = new TreeIterator(0);
	Process* p;
	Thread* t;
	Object* wait;

	processes->Reset();
	while (p = (Process*)processes->GetNextChild())
	{
		threads->SetParent(p);
		while (t = (Thread*)threads->GetNextChild())
		{
			if (t->state == WAIT)
			{
				t->objectWaits->Reset();
				while (wait = (Object*)t->objectWaits->CurrentItem())
				{
					if (wait == obj)
					{
						t->objectWaits->RemoveItem();
						t->objectWaits->Reset();
						if (!t->objectWaits->CurrentItem())
						{
							t->state = SLEEP;
							psRunQueue[t->GetAbsolutePriority()]->Enqueue(t);
						}
						else
						{
							if (!t->waitAll)
							{
								t->objectWaits->current = t->objectWaits->head = 0;
								t->state = SLEEP;
								psRunQueue[t->GetAbsolutePriority()]->Enqueue(t);
							}
						}
						break;
					}
					t->objectWaits->Next();
				}
			}
		}
	}
}

int Kernel::PsWaitForMultipleObjects(Object** objs, bool waitAll, int timeout)
{
	Thread* thread = Ps::GetCurrentThread();
	int i=0;
	while (objs[i])
		thread->objectWaits->AddItem(objs[i++]);

	if (timeout)
	{
		char name[64];
		char buf[32];
		Timer* timer;
		RtlCopyString(name, "/System/Timers/Thread ", 64);
		Runtime::ToString(thread->GetID(), buf);
		RtlConcatenateString(name, buf, 64);

		if (!(timer = (Timer*)Ob::Open(name, false)))
			timer = new Timer(name, timeout, false);
		else
			timer->SetTime(timeout);
		thread->objectWaits->AddItem(timer);
	}

	thread->waitAll = waitAll;
	thread->state = Ps::WAIT;
	psRunQueue[thread->GetAbsolutePriority()]->FindAndDequeue(thread);
	Ps::Yield();
}
