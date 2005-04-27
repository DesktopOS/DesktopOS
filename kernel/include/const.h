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

#define STATUS_OK 0
#define STATUS_DIRECTORY_NOT_FOUND -1
#define STATUS_DUPLICATE_DIRECTORY -2
#define STATUS_DUPLICATE_FILE -3
#define STATUS_NO_DRIVER_REGISTERED -4
#define STATUS_FILE_NOT_FOUND -5
#define STATUS_CANNOT_TERMINATE_IDLE_THREAD -6

namespace Kernel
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
		OBJECT, CONSOLE
	};
}

#endif
