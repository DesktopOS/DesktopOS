/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Thread
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;
using namespace Kernel::Ps;

extern Queue* psRunQueue[32];

Thread::Thread(void (*address)(), Process* ps, Ps::Priority priority)
: Object()
{
	type = THREAD;
	start = address;
	kernelStack = 0;
	stack = 0;
	this->priority = priority;
	time = 0;
	if (!ps)
		ps = Ps::GetCurrentProcess();
	Runtime::CopyString(name, "/Processes/");
	char buf[256];
	ps->GetName(buf);
	Runtime::ConcatenateString(name, buf);
	Runtime::ConcatenateString(name, "/Temporary");
	Create();
}

Status Thread::Create()
{
	Object::Create();
	char num[32];
	Runtime::ToString(id, num);
	Runtime::CopyString(name, num);

	kernelStack = (unsigned long)Memory::Allocate(4096) + 4096;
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
	psRunQueue[priority]->Enqueue(this);
	return OK;
}

Status Thread::Delete()
{
	if (state != TERMINATE)
		return OBJECT_IN_USE;
	else
	{
		Memory::Free((void*)(kernelStackTop - 4096));
		Memory::Free(objectWaits);
		return OK;
	}
}

Status Thread::Suspend()
{
	state = SUSPEND;
	psRunQueue[priority]->FindAndDequeue(this);
	return OK;
}

Status Thread::Resume()
{
	state = SLEEP;
	psRunQueue[priority]->Enqueue(this);
	return OK;
}

void Thread::Terminate()
{
	RemoveThreadWaitForObject(this);
	state = TERMINATE;
	psRunQueue[priority]->FindAndDequeue(this);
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
