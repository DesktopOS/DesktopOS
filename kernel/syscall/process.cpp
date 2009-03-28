#include <process.h>
#include <syscall.h>
using namespace Kernel;

Status Kernel::SysGetCurrentThreadHandle(unsigned* handle)
{
	try
	{
		*handle = ObCreateFileFromObject(GetCurrentThread());
		return STATUS_OK;
	}
	SYSCALL_CATCH
}

Status Kernel::SysSleep(unsigned time)
{
	try
	{
		Sleep(time);
		return STATUS_OK;
	}
	SYSCALL_CATCH
}

Status Kernel::SysTerminateThread(unsigned handle)
{
	try
	{
		SYSCALL_CONVERT_HANDLE(handle, Thread*, t);
		t->Terminate();
		return STATUS_OK;
	}
	SYSCALL_CATCH
}
