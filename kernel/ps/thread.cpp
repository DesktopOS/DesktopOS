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
	/*Console* c = (Console*)Ob::Open("/Devices/Console");
	char buf[32];
	Runtime::ToString((unsigned)address, buf, 16);
	c->WriteLine(buf);*/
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
						  "mov %%ebx, %%ebp": "=r"(stack):"r"(stack),"r"(Ps::StartThread) :"eax","ebx");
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
