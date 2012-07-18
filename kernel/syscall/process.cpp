#include <process.h>
#include <syscall.h>
using namespace Kernel;

Status Kernel::SysSleep(unsigned time)
{
	try
	{
		return Status::Success;
	}
	SYSCALL_CATCH
}

Status Kernel::SysTerminateThread(unsigned handle)
{
	try
	{
		//SYSCALL_CONVERT_HANDLE(handle, Thread*, t);
		//t->Terminate();
		return Status::Success;
	}
	SYSCALL_CATCH
}