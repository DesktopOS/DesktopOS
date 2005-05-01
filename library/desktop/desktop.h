/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* System call
* Desktop Core Library
****************************************/

#ifndef DESKTOP_H_131F1E7
#define DESKTOP_H_131F1E7

#include <const.h>
typedef unsigned size_t;
#define SYSCALL(a) __asm__ __volatile__ ("mov %1, %%eax; mov %2, %%ebx; int $80; mov %%eax, %0":"=m"(retval):"r"(a),"r"(param):"eax","ebx");

void* operator new(size_t size);

namespace Desktop
{
	enum Access
	{
		ReadWrite = 2, ReadOnly = 0
	};

	class Object
	{
	public:
		Object(unsigned);
		Object();
		Status Write(char* text);

		unsigned handle;
	};

	class Thread : public Object
	{
	public:
		Thread(unsigned);
		Thread(void(*address)(), Priority = MEDIUM);
		void Terminate();
	};

	class Device : public Object
	{
	public:
		Device(unsigned);
		Status Control(int, unsigned param1=0, unsigned param2=0, unsigned param3=0, unsigned param4=0);
	};

	Object* Open(char* path, bool wait=true);
	unsigned* AllocateVirtualPage(int pages = 1, Access rw = ReadWrite);
	void Sleep(unsigned time);
	Thread* GetCurrentThread();
}

#endif
