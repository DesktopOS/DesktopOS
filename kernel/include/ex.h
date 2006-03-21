/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Executive functions
* Desktop Core Component
****************************************/

#ifndef EX_H_13218A1
#define EX_H_13218A1

#include <ob.h>

namespace Kernel
{
	class Mutex : public Object
	{
	public:
		Mutex(const char* name, bool wait = false);
		Status Release();
		Status Wait();
	};
}

#endif
