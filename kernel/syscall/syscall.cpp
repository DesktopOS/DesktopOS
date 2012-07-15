/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* System call
* Desktop Core Component
****************************************/

#include <debug.h>
#include <io.h>
#include <kernel.h>
#include <memory.h>
#include <object.h>
#include <process.h>
#include <syscall.h>
using namespace Kernel;

bool keUsermode;

void* keSyscall[] = {
		(void*)Panic,									// 0
		//(void*)SysOpenFile,
		//(void*)SysAllocateVirtualMemory,
		//(void*)SysWrite,
		(void*)SysSleep,
		(void*)SysTerminateThread,
		//(void*)SysGetCurrentThreadHandle,
		//(void*)SysControlDevice,
		nullptr,
		//(void*)SysRead,
		(void*)SysGetCurrentDirectory,					// 10
		(void*)SysChangeDirectory,
		(void*)ObGetNameByHandle,
		(void*)Reboot,
		//(void*)TerminateProcess,
		//(void*)GetCurrentProcessHandle,
		(void*)nullptr,
		(void*)GetWorkingDirectory,
		(void*)GetParentProcess,
		//(void*)GetNextChild,
		(void*)Reset,									// 20
		(void*)Timer::GetTimeRemainingFromHandle,
		//(void*)Delete,
		(void*)GetProcessName,
		//(void*)GetArguments,
		(void*)ResetAttributes,
		(void*)GetSize,
		//(void*)Close,
		(void*)GetPriority,
		nullptr,
		(void*)SetThreadPriority,						// 30
		(void*)GetThreadPriority,
		(void*)SuspendThread,
		(void*)ResumeThread,
		(void*)GetAbsoluteThreadPriority,
		(void*)GetProcessingTime,
		(void*)nullptr,
		(void*)GetThreadProcessingTime,
		(void*)LoadLibrary,
		(void*)ObGetFullPath,
		//(void*)GetAttribute,							// 40
		(void*)GetAttributeSize,
		//(void*)SetAttribute,
		//(void*)GetNextAttribute,
		(void*)ResolveSymbol,
		(void*)GetMemoryUsage,
		(void*)GetEventStatus,
		(void*)SetEventStatus,
		(void*)PulseEvent,
		//(void*)Wait,
		(void*)GetUptime,								// 50
		(void*)ObWaitForMultipleObjectsByHandle,
		//(void*)SysAttachDevice,
		//(void*)ObMountByHandle,
		(void*)ResolveSymbolByName,
		//(void*)ObSetNameByHandle,
		(void*)ObGetIDByHandle,
		//(void*)ReleaseSemaphore,
		(void*)GetCurrentTime,
		(void*)GetVersion,
		(void*)GetSystemInformation,					// 60
		(void*)MapByHandle,
		(void*)FreeVirtualMemoryByHandle,
		//(void*)ObDeleteByHandle,
		//(void*)SysSeek,
		//(void*)SetError,
		(void*)SysCreateDriver,
		(void*)SysCreateObject,
		(void*)SysCreateThread,
		//(void*)SysCreateSemaphore
};

unsigned Kernel::SystemCall(int call, unsigned* param)
{
	DbgPrintf("Syscall %d", call);
	unsigned ret;
	keUsermode = true;
	/*for (int i=7; i>=0; i--)
		__asm__ __volatile__ ("push %0": :"r"(param[i]));
	__asm__ __volatile__ ("call *%1\n"
						  "mov %%eax, %0\n"
						  "add $32, %%esp": "=r"(ret) : "m"(keSyscall[call]));*/
	keUsermode = false;
	return ret;
}
