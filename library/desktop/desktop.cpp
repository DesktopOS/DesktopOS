/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* System call
* Desktop Core Library
****************************************/

#define SYSCALL(a) __asm__ __volatile__ ("mov %1, %%eax; mov %2, %%ebx; int $80; mov %%eax, %0":"=r"(retn):"r"(a),"r"(param):"eax","ebx");

#include <desktop.h>
using namespace Desktop;

extern "C" void* malloc(unsigned long n);

unsigned param[8];
unsigned retn;

Object* Desktop::Open(char* path)
{
	int type;
	Object* ob;
	param[0] = (unsigned)path;
	param[1] = (unsigned)&type;
	SYSCALL(OB_OPEN);
	switch (type)
	{
	case CONSOLE:
		ob = new Console(retn);
		return ob;
	default:
		ob = new Object(retn);
		return ob;
	}
}

Object::Object(unsigned handle)
{
	if (!handle)
	{
		unsigned char* ch = 0;
		*ch = 7;
	}
	this->handle = handle;
}

Console::Console(unsigned handle)
: Object(handle)
{
}

unsigned* Desktop::AllocateVirtualPage(int pages, Access rw)
{
	param[0] = pages;
	param[1] = rw;
	SYSCALL(MM_ALLOCATEVIRTUALPAGE);
	return (unsigned*)retn;
}

void* operator new(size_t size)
{
	return malloc(size);
}

void Console::WriteLine(char* text)
{
	param[0] = handle;
	param[1] = (unsigned)text;
	SYSCALL(OB_CONSOLE_WRITELINE);
}
