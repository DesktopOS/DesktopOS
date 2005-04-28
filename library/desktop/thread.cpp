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
