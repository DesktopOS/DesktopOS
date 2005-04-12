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

Thread::Thread(void (*address)(), Process* ps, Ps::Priority priority)
: Object()
{
	start = address;
	kernelStack = 0;
	this->priority = priority;
	if (!ps)
		ps = Ps::GetCurrentProcess();
	Runtime::CopyString(name, "/Processes/");
	Runtime::ConcatenateString(name, ps->GetName());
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
	/*if (!Runtime::CompareString(((Object*)parent)->GetName(), "System"))
		stack = (unsigned)Memory::AllocateVirtualPage() + 4096;
	else
		stack = 0;*/
	state = SLEEP;
	objectWaits = new LinkedList();
	if (1)//((Process*)parent)->IsSystem())
	{
		__asm__ __volatile__ ("mov %%esp, %%eax\n"
						  "mov %%ebp, %%ebx\n"
						  "mov %1, %%esp\n"
						  "mov %%esp, %%ebp\n"
						  "pushf\n"
						  "push %%cs\n"
						  "push %2\n"
						  "pusha\n"
						  "push %%gs\n"
						  "push %%fs\n"
						  "push %%es\n"
						  "push %%ds\n"
						  "mov %%esp, %0\n"
						  "mov %%eax, %%esp\n"
						  "mov %%ebx, %%ebp": "=r"(kernelStack):"r"(kernelStack),"r"(Ps::StartThread) :"eax","ebx");
	}
	else
	{
		__asm__ __volatile__ ("mov %%esp, %%eax\n"
							"mov %%ebp, %%ebx\n"
							"mov %1, %%esp\n"
							"mov %%esp, %%ebp\n"
							"push $0x23\n"
							"push %3\n"
							"pushf\n"
							"push $0x1B\n"
							"push %2\n"
							//"pusha\n"
							"push eax\n"
							"push ecx\n"
							"push ebx\n"
							"push edx\n"
							"push ebp\n"
							"push esi\n"
							"push edi\n"
							"push $0x23\n"
							"push $0x23\n"
							"push $0x23\n"
							"push $0x23\n"
							"mov %%esp, %0\n"
							"mov %%eax, %%esp\n"
							"mov %%ebx, %%ebp": "=r"(kernelStack):"r"(kernelStack),"r"(Ps::StartThread),"r"(stack) :"eax","ebx");
	}
	return Ok;
}

Status Thread::Suspend()
{
	state = SUSPEND;
	return Ok;
}

Status Thread::Resume()
{
	state = SLEEP;
	return Ok;
}

Status Thread::SetState(Ps::State state)
{
	this->state = state;
}
