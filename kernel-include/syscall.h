/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* System call support
* Desktop Core Component
****************************************/

#ifndef SYSCALL_H_1328DCD
#define SYSCALL_H_1328DCD

#include <const.h>

#define SYSCALL_CATCH	catch (std::exception& e) \
						{ \
							return ExceptionToStatus(&e); \
						} \
						catch (...) \
						{ \
							return STATUS_UNKNOWN; \
						}

namespace Kernel
{
	class Object;

	Status SysAllocateVirtualMemory(unsigned size, int flags, void* preferredBase, void* physicalBacking, unsigned process, void** address);
	Status SysChangeDirectory(const char* path);
	Status SysRead(int handle, char* buffer, fileoffset length, fileoffset start, fileoffset* retval);
	Status SysWrite(int handle, const char* text, fileoffset start, fileoffset length, fileoffset* retval);
}

#endif
