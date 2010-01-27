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
#include <exceptions.h>
#include <process.h>

#define SYSCALL_CATCH	catch (std::exception& e) \
						{ \
							Kernel::Panic("An exception has occurred. This would normally be converted to a status code and handled in user mode. However, the user mode status to exception conversion code is not in place.", (unsigned)ExceptionToStatus(&e)); \
							return Kernel::ExceptionToStatus(&e); \
						}

#define SYSCALL_CONVERT_HANDLE(x,y,z)	Kernel::Object* _syscall_obj = Kernel::GetObjectFromHandle(x); \
										y z = dynamic_cast<y>(_syscall_obj); \
										if (!z) \
											throw Kernel::IncorrectTypeException();


namespace Kernel
{
	class Object;

	Status SysAllocateVirtualMemory(unsigned size, int flags, void* preferredBase, void* physicalBacking, unsigned process, void** address);
	Status SysChangeDirectory(const char* path);
	Status SysCreateDriver(const char* name, int flags, unsigned* handle);
	Status SysCreateObject(const char* name, int flags, CreateObjectMode createMode, unsigned* handle);
	Status SysCreateProcess(const char* name, int flags, const char** args, Priority priority, unsigned* handle);
	Status SysCreateSemaphore(const char* name, int flags, CreateObjectMode createMode, int signaled, unsigned* handle);
	Status SysCreateThread(void(*address)(), int flags, unsigned ps, ThreadPriority priority, void (*userAddress)(), unsigned* handle);
	Status SysControlDevice(unsigned handle, int code, int param1, int param2, int param3, int param4, int param5, int* ret);
	Status SysGetCurrentDirectory(char* path);
	Status SysGetCurrentThreadHandle(unsigned* handle);
	Status SysRead(unsigned handle, char* buffer, fileoffset length, fileoffset start, fileoffset* retval);
	Status SysSleep(unsigned time);
	Status SysTerminateThread(unsigned handle);
	Status SysWrite(unsigned handle, const char* text, fileoffset start, fileoffset length, fileoffset* retval);
}

#endif
