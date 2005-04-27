/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Kernel constants
* Desktop Core Component
****************************************/

#ifndef CONST_H_131F182
#define CONST_H_131F182

namespace Desktop
{
	enum Status
	{
		Ok, WaitForObject, DIRECTORY_NOT_EMPTY, FILE_NOT_FOUND, INVALID_IMAGE, OUT_OF_MEMORY, NOT_IMPLEMENTED, INVALID_HANDLE
	};

	enum SysCall
	{
		OB_OPEN = 1, MM_ALLOCATEVIRTUALPAGE = 2, OB_WRITE = 3, PS_SLEEP = 4, THREAD_TERMINATE = 5
	};

	enum ObjectType
	{
		OBJECT, CONSOLE, THREAD
	};
}

#endif
