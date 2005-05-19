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
		OK = 1,
		WAIT_FOR_OBJECT = 2,
		DIRECTORY_NOT_EMPTY = 3,
		FILE_NOT_FOUND = 4,
		INVALID_IMAGE = 5,
		OUT_OF_MEMORY = 6,
		NOT_IMPLEMENTED = 7,
		INVALID_HANDLE = 8,
		OBJECT_IN_USE = 9
	};

	enum SysCall
	{
		OB_OPEN = 1,
		MM_ALLOCATEVIRTUALPAGE = 2,
		OBJECT_WRITE = 3,
		PS_SLEEP = 4,
		THREAD_TERMINATE = 5,
		PS_GETCURRENTTHREAD = 6,
		DEVICE_CONTROL = 7,
		OB_CREATE = 8,
		OBJECT_READ = 9,
		OB_GETCURRENTDIRECTORY = 10,
		OB_CHANGEDIRECTORY = 11,
		OBJECT_GETNAME = 12,
		KE_SHUTDOWN = 13,
		PROCESS_TERMINATE = 14,
		PS_GETCURRENTPROCESS = 15,
		PS_GETERROR = 16,
		PROCESS_GETWORKINGDIRECTORY = 17,
		PROCESS_GETPARENTPROCESS = 18,
		OBJECT_GETNEXTCHILD = 19,
		OBJECT_RESET = 20,
		TIMER_GETTIMEREMAINING = 21,
		OB_DELETE = 22,
		PROCESS_GETPROCESSNAME = 23,
		PS_GETARGUMENTS = 24,
		FILE_READ = 25,
		FILE_GET_SIZE = 26,
		OBJECT_CLOSE = 27
	};

	enum ObjectType
	{
		OBJECT = 1,
		DEVICE = 2,
		THREAD = 3,
		TIMER = 4,
		PROCESS = 5,
		FILE = 6
	};

	enum Color
	{
		Black = 0,
		Blue = 0x0100,
		Green = 0x0200,
		Cyan = 0x0300,
		Red = 0x0400,
		Magenta = 0x0500,
		Brown = 0x0600,
		White = 0x0700,
		Grey = 0x0800,
		LightBlue = 0x0900,
		LightGreen = 0x0A00,
		LightCyan = 0x0B00,
		LightRed = 0x0C00,
		LightMagenta = 0x0D00,
		Yellow = 0x0E00,
		BrightWhite = 0x0F00
	};

	enum ConsoleControl
	{
		CONSOLE_SET_COLOR = 1,
		CONSOLE_SET_BACKGROUND_COLOR = 2,
		CONSOLE_WRITE_AT_POSITION = 3,
		CONSOLE_CLEAR_SCREEN = 4
	};
}

#endif
