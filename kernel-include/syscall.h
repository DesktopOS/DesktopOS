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
#include <debug.h>

#define SYSCALL_CATCH	catch (std::exception& e) \
						{ \
							Kernel::Panic("An exception has occurred. This would normally be converted to a status code and handled in user mode. However, the user mode status to exception conversion code is not in place.", (unsigned)ExceptionToStatus(&e)); \
							return ExceptionToStatus(&e); \
						}

#define SYSCALL_CONVERT_HANDLE(x,y,z)	Kernel::Object* _syscall_obj = GetObjectFromHandle(x); \
										y z = dynamic_cast<y>(_syscall_obj); \
										if (!z) \
											throw IncorrectTypeException();


namespace Kernel
{
	class Object;

	Status SysAllocateVirtualMemory(unsigned size, int flags, void* preferredBase, void* physicalBacking, unsigned process, void** address);
	Status SysChangeDirectory(const char* path);
	Status SysGetCurrentThreadHandle(unsigned* handle);
	Status SysRead(unsigned handle, char* buffer, fileoffset length, fileoffset start, fileoffset* retval);
	Status SysSleep(unsigned time);
	Status SysTerminateThread(unsigned handle);
	Status SysWrite(unsigned handle, const char* text, fileoffset start, fileoffset length, fileoffset* retval);
}

#endif
