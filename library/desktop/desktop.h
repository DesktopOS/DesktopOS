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
#include <stddef.h>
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
		unsigned handle;
	};

	class Console : public Object
	{
	public:
		Console(unsigned);
		void WriteLine(char* text);
	};

	Object* Open(char* path);
	unsigned* AllocateVirtualPage(int pages = 1, Access rw = ReadWrite);
}

#endif
