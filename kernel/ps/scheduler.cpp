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
using namespace Kernel;
using namespace Kernel::Process;

ProcessInfo tasks[32];
int nextTask, numTasks, psNextId;

void Process::RunNextTask()
{
	//Console* con = Console::CurrentConsole;
	unsigned *esp;
	if (nextTask >= numTasks)
		nextTask = 0;
	//con->Write(RtlUnsignedIntegerToString(nextTask));
	/*tasks[nextTask].eax = 1;
	esp = (unsigned *)tasks[nextTask].esp;
	esp--;
	*esp = tasks[nextTask].eflags;
	esp--;
	__asm__ __volatile__(
		"mov %%cs,%0\n"
		: "=m"(*esp));
	esp--;
	*esp = tasks[nextTask].eip;
	tasks[nextTask].esp = (unsigned)esp;
	__asm__ __volatile__(
		"movl %0,%%esp\n"
		"popa\n"
		"movl -20(%%esp),%%esp\n"
		"iret\n"
		:
		: "m"(tasks[nextTask]));*/
	//asm volatile("ljmp %0": :"m"(tasks[nextTask].eip));
}

void Process::InitializeScheduler()
{
	nextTask = numTasks = psNextId = 0;
}

void Process::AddTask(void (*address)())
{
	save_registers(tasks[nextTask]);
	tasks[nextTask].esp = (unsigned long)MmAllocatePage;
	tasks[nextTask].eip = (unsigned long)address;
	tasks[nextTask].eflags = 0x200;
	tasks[nextTask++].id = psNextId++;
	numTasks++;
}
