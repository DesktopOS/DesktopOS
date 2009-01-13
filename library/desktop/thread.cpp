/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
* 
* Thread object
* Desktop Core Library
****************************************/

#include <desktop.h>
using namespace Desktop;

extern unsigned long param[8];
extern unsigned long retval;

Thread::Thread(unsigned handle)
: Object(handle)
{
	type = THREAD;
}

Thread::Thread(void (*address)(), int flags, ThreadPriority priority, Process* process)
{
	type = THREAD;
	param[0] = THREAD;
	param[1] = (unsigned)&ThreadStartup;
	if (process)
		param[2] = process->handle;
	else
		param[2] = 0;
	param[3] = flags;
	param[4] = priority;
	param[5] = (unsigned)address;
	SYSCALL(OB_CREATE);
	handle = retval;
}

unsigned Thread::GetAbsolutePriority()
{
	param[0] = handle;
	SYSCALL(THREAD_GET_ABSOLUTE_PRIORITY);
	return retval;
}

unsigned Thread::GetPriority()
{
	param[0] = handle;
	SYSCALL(THREAD_GET_PRIORITY);
	return retval;
}

unsigned Thread::GetProcessingTime()
{
	param[0] = handle;
	SYSCALL(THREAD_GET_PROCESSING_TIME);
	return retval;
}

void Thread::Resume()
{
	param[0] = handle;
	SYSCALL(THREAD_RESUME);
}

void Thread::SetPriority(ThreadPriority priority)
{
	param[0] = handle;
	param[1] = priority;
	SYSCALL(THREAD_SET_PRIORITY);
}

void Thread::Suspend()
{
	param[0] = handle;
	SYSCALL(THREAD_SUSPEND);
}

void Thread::Terminate()
{
	param[0] = handle;
	SYSCALL(THREAD_TERMINATE);
}

Thread* Desktop::GetCurrentThread()
{
	SYSCALL(PS_GET_CURRENT_THREAD);
	return new Thread(retval);
}
