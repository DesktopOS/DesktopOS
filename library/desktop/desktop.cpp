/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* System call
* Desktop Core Library
****************************************/

#include <desktop.h>
using namespace Desktop;

extern "C" void* malloc(unsigned long n);

unsigned param[8];
unsigned retval;

Object* Desktop::Open(char* path, bool wait)
{
	int type;
	Object* ob;
	unsigned handle;
	param[0] = (unsigned)path;
	param[1] = (unsigned)&type;
	param[2] = (unsigned)wait;
	SYSCALL(OB_OPEN);
	handle = retval;
	switch (type)
	{
	case DEVICE:
		return new Device(handle);
	case THREAD:
		return new Thread(handle);
	case TIMER:
		return new Timer(handle);
	default:
		return new Object(handle);
	}
}

unsigned* Desktop::AllocateVirtualPage(int pages, Access rw)
{
	param[0] = pages;
	param[1] = rw;
	SYSCALL(MM_ALLOCATEVIRTUALPAGE);
	return (unsigned*)retval;
}

void* operator new(size_t size)
{
	return malloc(size);
}

void Desktop::Sleep(unsigned time)
{
	param[0] = time;
	SYSCALL(PS_SLEEP);
}

Object* Desktop::GetCurrentDirectory()
{
	SYSCALL(OB_GETCURRENTDIRECTORY);
	return new Object(retval);
}

Status Desktop::ChangeDirectory(char* path)
{
	param[0] = (unsigned)path;
	SYSCALL(OB_CHANGEDIRECTORY);
	if (!retval)
		return FILE_NOT_FOUND;
	else
		return OK;
}

Status Desktop::Shutdown()
{
	SYSCALL(KE_SHUTDOWN);
}
