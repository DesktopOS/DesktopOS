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
using namespace Kernel;
using namespace Kernel::Process;

ProcessInfo tasks[32];
int nextTask, numTasks, psNextId;

unsigned ScheduleNext()
{
	if (nextTask >= 0)
	{
		__asm__ __volatile__ ("mov %%esp, %0": "=r"(tasks[nextTask].esp));
		tasks[nextTask].esp += 8;
	}
	if (++nextTask >= numTasks)
		nextTask = 0;
	/*char buf[32];
	Rtl::ToString(tasks[nextTask].esp, buf, 16);
	Console::CurrentConsole->WriteLine(buf);*/
	return tasks[nextTask].esp;
}

void Process::InitializeScheduler()
{
	numTasks = psNextId = 0;
	nextTask = -1;
}

void Process::CreateThread(void (*address)())
{
	tasks[psNextId].esp = (unsigned long)MmAllocatePage() + 4096;
	tasks[psNextId].id = psNextId;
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
						  "mov %%ebx, %%ebp": "=r"(tasks[psNextId].esp):"r"(tasks[psNextId].esp),"r"(address) :"eax","ebx");
	numTasks++;
	psNextId++;
}
