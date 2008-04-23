/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2008 Andrew Harper
* 
* System call
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

bool keUsermode;

void* keSyscall[] = {
		(void*)Debug,									// 0
		(void*)SysOpenFile,
		(void*)MmAllocateVirtualMemory,
		(void*)SysWrite,
		(void*)Sleep,
		(void*)TerminateThread,
		(void*)GetCurrentThreadHandle,
		(void*)Io::Control,
		(void*)Create,
		(void*)SysRead,
		(void*)GetCurrentDirectory,					// 10
		(void*)ObChangeDirectory,
		(void*)ObGetNameByHandle,
		(void*)Reboot,
		(void*)TerminateProcess,
		(void*)GetCurrentProcessHandle,
		(void*)GetError,
		(void*)GetWorkingDirectory,
		(void*)GetParentProcess,
		(void*)GetNextChild,
		(void*)Reset,								// 20
		(void*)Timer::GetTimeRemainingFromHandle,
		(void*)Delete,
		(void*)GetProcessName,
		(void*)GetArguments,
		(void*)ResetAttributes,
		(void*)GetSize,
		(void*)Close,
		(void*)GetPriority,
		(void*)SetPriority,
		(void*)SetThreadPriority,					// 30
		(void*)GetThreadPriority,
		(void*)SuspendThread,
		(void*)ResumeThread,
		(void*)GetAbsoluteThreadPriority,
		(void*)GetProcessingTime,
		(void*)Yield,
		(void*)GetThreadProcessingTime,
		(void*)PsLoadLibrary,
		(void*)ObGetFullPath,
		(void*)GetAttribute,						// 40
		(void*)GetAttributeSize,
		(void*)SetAttribute,
		(void*)GetNextAttribute,
		(void*)ResolveSymbol,
		(void*)GetMemoryUsage,
		(void*)GetEventStatus,
		(void*)SetEventStatus,
		(void*)PulseEvent,
		(void*)Wait,
		(void*)KeGetUptime,								// 50
		(void*)ObWaitForMultipleObjectsByHandle,
		(void*)IoAttachDeviceByHandle,
		(void*)ObMountByHandle,
		(void*)PsResolveSymbolByName,
		(void*)ObSetNameByHandle,
		(void*)ObGetIDByHandle,
		(void*)ExReleaseSemaphore,
		(void*)KeGetCurrentTime,
		(void*)KeGetVersion,
		(void*)KeGetSystemInformation,					// 60
		(void*)MmMapByHandle,
		(void*)MmFreeVirtualMemoryByHandle,
		(void*)ObDeleteByHandle,
		(void*)SysSeek,
		(void*)SetError
};

unsigned SystemCall(int call, unsigned* param)
{
	DbgPrintf("Syscall %d", call);
	unsigned ret;
	keUsermode = true;
	for (int i=7; i>=0; i--)
		__asm__ __volatile__ ("push %0": :"r"(param[i]));
	__asm__ __volatile__ ("call *%1\n"
						  "mov %%eax, %0\n"
						  "add $32, %%esp": "=r"(ret) : "m"(keSyscall[call]));
	keUsermode = false;
	return ret;
}
