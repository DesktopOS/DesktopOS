/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Thread
* Desktop Core Component
****************************************/

#include <ps.h>
#include <mm.h>
#include <rtl.h>
#include <const.h>
using namespace Kernel;
using namespace Kernel::Process;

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

Status Thread::SetState(Process::State state)
{
	this->state = state;
}
