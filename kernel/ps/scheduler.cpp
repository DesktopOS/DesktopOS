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

int psNumTasks, psNextId, psQuantum;
bool psHasFirstTaskRun;
Thread* psCurrentThread;
Object *psTasks, *psTimers;

unsigned ScheduleNext(unsigned stack)
{
	static TreeIterator* timers = new TreeIterator(Ob::Open("/Timers"));
	static TreeIterator* timerTasks = new TreeIterator(Ob::Open("/Processes/System"));
	static TreeIterator* tasks = new TreeIterator(Ob::Open("/Processes/System"));
	Thread* thread = 0;
	Timer* timer;
	Object* wait;

	while (timer = (Timer*)timers->GetNextChild())
	{
		timer->DecrementTimeRemaining();
		if (timer->GetTimeRemaining() == 0)
		{
			while (thread = (Thread*)timerTasks->GetNextChild())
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
			timerTasks->Reset();
		}
	}
	timers->Reset();

	if (psHasFirstTaskRun)
	{
		if (--psQuantum > 0)
			return stack;
		psCurrentThread->stack = stack;
	}
	else
		psHasFirstTaskRun = true;
	psQuantum = 2;

	while (thread = (Thread*)tasks->GetNextChild(true))
	{
		if (thread->state == TERMINATE && thread->GetID())
			Ob::Delete(psCurrentThread);
		else if ((thread->state == SLEEP || thread->state == RUN))// && (thread->priority >= psCurrentThread->priority || (psCurrentThread->state != SLEEP && psCurrentThread->state != RUN)))
		{
			psCurrentThread = thread;
			psCurrentThread->state = RUN;
			return thread->stack;
		}
	}
}

void Process::InitializeScheduler()
{
	psHasFirstTaskRun = false;
	psQuantum = 0;
	psCurrentThread = 0;
	psTasks = Ob::Open("/Processes/System");
	psTimers = Ob::Open("/Timers");
}

void Process::StartThread()
{
	psCurrentThread->start();
	if (EndThread() == STATUS_CANNOT_TERMINATE_IDLE_THREAD)
		while (true);
}

int Process::EndThread()
{
	if (psCurrentThread->GetID() == 0)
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

Status Thread::SetState(Process::State state)
{
	this->state = state;
}

void Process::AddThreadWaitForObject(Object* obj)
{
	psCurrentThread->objectWaits->AddItem(obj);
}

Thread::Thread(void (*address)(), Process::Priority priority)
: Object()
{
	start = address;
	this->priority = priority;
	Runtime::CopyString(name, "/Processes/System/Temporary");
	Create();
}

Status Thread::Create()
{
	Object::Create();
	char num[32];
	Runtime::ToString(id, num);
	Runtime::CopyString(name, num);

	stack = (unsigned long)Memory::Allocate(4096) + 4096;
	state = SLEEP;
	objectWaits = new LinkedList();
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
						  "mov %%ebx, %%ebp": "=r"(stack):"r"(stack),"r"(Process::StartThread) :"eax","ebx");
	return Ok;
}
