/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* System call
* Desktop Core Library
****************************************/

#define SYSCALL(a) __asm__ __volatile__ ("mov %1, %%eax; mov %2, %%ebx; int $80; mov %%eax, %0":"=r"(retval):"r"(a),"r"(param):"eax","ebx");

#include <desktop.h>
using namespace Desktop;

extern "C" void* malloc(unsigned long n);

unsigned param[8];
unsigned retval;

Object* Desktop::Open(char* path, bool wait)
{
	int type;
	Object* ob;
	param[0] = (unsigned)path;
	param[1] = (unsigned)&type;
	param[2] = (unsigned)wait;
	SYSCALL(OB_OPEN);
	switch (type)
	{
	default:
		ob = new Object(retval);
		return ob;
	}
}

Object::Object(unsigned handle)
{
	if (handle == 8192)
		handle = 0;
	this->handle = handle;
}

Status Object::Write(char* text)
{
	param[0] = handle;
	param[1] = (unsigned)text;
	SYSCALL(OB_WRITE);
	return (Status)retval;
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
