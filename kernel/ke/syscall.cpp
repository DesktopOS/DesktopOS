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
		(void*)Ob::OpenHandle,
		(void*)MmAllocateVirtualMemory,
		(void*)Ob::Write,
		(void*)Ps::Sleep,
		(void*)Ps::TerminateThread,
		(void*)Ps::GetCurrentThreadHandle,
		(void*)Io::Control,
		(void*)Ob::Create,
		(void*)ObReadByHandle,
		(void*)Ob::GetCurrentDirectory,					// 10
		(void*)ObChangeDirectory,
		(void*)ObGetNameByHandle,
		(void*)Reboot,
		(void*)Ps::TerminateProcess,
		(void*)Ps::GetCurrentProcessHandle,
		(void*)Ps::GetError,
		(void*)Ps::GetWorkingDirectory,
		(void*)Ps::GetParentProcess,
		(void*)Ob::GetNextChild,
		(void*)Ob::Reset,								// 20
		(void*)Timer::GetTimeRemainingFromHandle,
		(void*)Ob::Delete,
		(void*)Ps::GetProcessName,
		(void*)Ps::GetArguments,
		(void*)Ob::ResetAttributes,
		(void*)Ob::GetSize,
		(void*)Ob::Close,
		(void*)Ps::GetPriority,
		(void*)Ps::SetPriority,
		(void*)Ps::SetThreadPriority,					// 30
		(void*)Ps::GetThreadPriority,
		(void*)Ps::SuspendThread,
		(void*)Ps::ResumeThread,
		(void*)Ps::GetAbsoluteThreadPriority,
		(void*)Ps::GetProcessingTime,
		(void*)Ps::Yield,
		(void*)Ps::GetThreadProcessingTime,
		(void*)PsLoadLibrary,
		(void*)ObGetFullPath,
		(void*)Ob::GetAttribute,						// 40
		(void*)Ob::GetAttributeSize,
		(void*)Ob::SetAttribute,
		(void*)Ob::GetNextAttribute,
		(void*)Ps::ResolveSymbol,
		(void*)Ps::GetMemoryUsage,
		(void*)Ps::GetEventStatus,
		(void*)Ps::SetEventStatus,
		(void*)Ps::PulseEvent,
		(void*)Ob::Wait,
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
		(void*)ObDeleteByHandle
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
