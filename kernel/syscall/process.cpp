#include <process.h>
#include <syscall.h>
using namespace Kernel;

Status Kernel::SysCreateProcess(const char* name, int flags, const char** args, ProcessPriority::Enum priority, unsigned* handle)
{
	try
	{
		/*File* h = new File(CreateProcess(name, flags, args, priority));
		GetCurrentProcess()->handles[h->GetHandle()] = h;
		*handle = h->GetHandle();*/
		return STATUS_OK;
	}
	SYSCALL_CATCH
}

Status Kernel::SysCreateThread(void(*address)(), int flags, unsigned ps, ThreadPriority priority, void (*userAddress)(), unsigned* handle)
{
	try
	{
		Process* p = GetCurrentProcess();
		File* h = new File(CreateThread(address, flags, p, priority, userAddress));
		//GetCurrentProcess()->handles[h->GetHandle()] = h;
		*handle = h->GetHandle();
		return STATUS_OK;
	}
	SYSCALL_CATCH
}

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
