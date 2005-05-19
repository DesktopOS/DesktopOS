/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Thread object
* Desktop Core Library
****************************************/

#include <desktop.h>
using namespace Desktop;

extern unsigned param[8];
extern unsigned retval;

Thread::Thread(unsigned handle)
: Object(handle)
{
}

Thread::Thread(void (*address)(), bool wait, ThreadPriority priority)
{
	param[0] = THREAD;
	param[1] = (unsigned)address;
	param[2] = wait;
	param[3] = priority;
	SYSCALL(OB_CREATE);
	handle = retval;
}

void Thread::Terminate()
{
	param[0] = handle;
	SYSCALL(THREAD_TERMINATE);
}

Thread* Desktop::GetCurrentThread()
{
	SYSCALL(PS_GETCURRENTTHREAD);
	return new Thread(retval);
}
