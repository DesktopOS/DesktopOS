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
	__asm__ __volatile__ ("pop %%eax\n"
						  "mov %0, %%ebp\n"
						  "mov %1, %%esp\n"
						  "popa\n"
						  "iret": :"r"(tasks[nextTask].ebp),"r"(tasks[nextTask].esp));
}

void Process::InitializeScheduler()
{
	nextTask = numTasks = psNextId = 0;
}

void Process::AddTask(void (*address)())
{
	//save_registers(tasks[nextTask]);
	tasks[nextTask].ebp = (unsigned long)MmAllocatePage();
	tasks[nextTask].esp = tasks[nextTask].ebp;
	tasks[nextTask].eip = (unsigned long)address;
	tasks[nextTask].eflags = 0x200;
	tasks[nextTask].id = psNextId++;
	unsigned* stack = (unsigned*)tasks[nextTask].ebp;
	__asm__ __volatile__ ("mov %%esp, %%eax\n"
						  "mov %%ebp, %%ebx\n"
						  "mov %0, %%esp\n"
						  "mov %%esp, %%ebp\n"
						  "push %1\n"
						  "push %%cs\n"
						  "pusha\n"
						  "mov %%eax, %%esp\n"
						  "mov %%ebx, %%ebp": :"r"(tasks[nextTask].ebp),"r"(tasks[nextTask].eip) :"eax","ebx");
	numTasks++;
	nextTask++;
}
