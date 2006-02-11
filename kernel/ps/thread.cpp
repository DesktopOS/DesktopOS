/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Thread
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;
using namespace Kernel::Ps;

extern Queue* psRunQueue[32];
extern bool psHasFirstTaskRun;

Thread::Thread(void (*address)(), Process* ps, bool wait, Ps::ThreadPriority priority, void (*userAddress)())
: Object()
{
	type = THREAD;
	start = address;
	this->userAddress = userAddress;
	kernelStack = 0;
	stack = 0;
	this->priority = priority;
	time = 0;
	Runtime::CopyString(name, "/System/Processes/");
	if (!ps)
		ps = GetCurrentProcess();
	Runtime::ConcatenateString(name, ps->name);
	Runtime::ConcatenateString(name, "/Temporary");
	Create();
}

Status Thread::Create()
{
	Object::Create();
	char num[32];
	Runtime::ToString(id, num);
	Runtime::CopyString(name, num);

	kernelStack = (unsigned long)Memory::Allocate(8192, true) + 8192;
	kernelStackTop = kernelStack;
	state = SLEEP;
	objectWaits = new LinkedList();
	void (*StartThread)();
	if (((Process*)parent)->IsSystem())
		StartThread = Ps::StartKernelThread;
	else
		StartThread = Ps::StartUserThread;
	__asm__ __volatile__ ("mov %%esp, %%eax\n"
						  "mov %%ebp, %%ebx\n"
						"mov %1, %%esp\n"
						"mov %%esp, %%ebp\n"
						"pushf\n"
						"push $0x8\n"
						"push %2\n"
						"pusha\n"
						"push $0x10\n"
						"push $0x10\n"
						"push $0x10\n"
						"push $0x10\n"
						"mov %%esp, %0\n"
						"mov %%eax, %%esp\n"
						"mov %%ebx, %%ebp": "=r"(kernelStack):"r"(kernelStack),"r"(StartThread) :"eax","ebx");
	psRunQueue[GetAbsolutePriority()]->Enqueue(this);
	return OK;
}

Status Thread::Delete()
{
	Status err = Object::Delete();
	if (err == OK)
	{
		if (state != TERMINATE)
			return OBJECT_IN_USE;
		else
		{
			Memory::Free((void*)(kernelStackTop - 8192));
			Memory::Free(objectWaits);
			return OK;
		}
	}
	else
		return err;
}

unsigned Thread::GetAbsolutePriority()
{
	int pri = ((Process*)parent)->priority;
	pri += priority;
	if (pri < 0)
		pri = 0;
	if (pri > 31)
		pri = 31;
	return (unsigned)pri;
}

unsigned Thread::GetPriority()
{
	return priority;
}

unsigned Thread::GetProcessingTime()
{
	return time * 10;
}

void Thread::SetPriority(ThreadPriority priority)
{
	if (state == SLEEP || state == RUN)
	{
		psRunQueue[GetAbsolutePriority()]->FindAndDequeue(this);
		this->priority = priority;
		psRunQueue[GetAbsolutePriority()]->Enqueue(this);
	}
	else
		this->priority = priority;
}

Status Thread::Suspend()
{
	state = SUSPEND;
	psRunQueue[GetAbsolutePriority()]->FindAndDequeue(this);
	return OK;
}

Status Thread::Resume()
{
	state = SLEEP;
	psRunQueue[GetAbsolutePriority()]->Enqueue(this);
	return OK;
}

void Thread::Terminate()
{
	RemoveThreadWaitForObject(this);
	state = TERMINATE;
	psRunQueue[GetAbsolutePriority()]->FindAndDequeue(this);
	if (Ps::GetCurrentThread() == this)
		Ps::Yield();
}

void Ps::TerminateThread(unsigned handle)
{
	Thread* t;
	if ((t = (Thread*)Ob::GetObjectFromHandle(handle)) && t->type == THREAD)
		t->Terminate();
}

unsigned Ps::GetCurrentThreadHandle()
{
	ObjectHandle* h = new ObjectHandle(GetCurrentThread());
	GetCurrentProcess()->handles->AddItem(h);
	return h->handle;
}
