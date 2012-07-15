#include <process.h>
#include <syscall.h>
using namespace Kernel;

Status Kernel::SysCreateThread(void(*address)(), int flags, unsigned ps, ThreadPriority priority, void (*userAddress)(), unsigned* handle)
{
	try
	{
		Process* p = ProcessManager::CurrentProcess;
		/*File* h = new File(CreateThread(address, flags, p, priority, userAddress));
		//ProcessManager::CurrentProcess->handles[h->GetHandle()] = h;
		*handle = h->GetHandle();*/
		return Status::Success;
	}
	SYSCALL_CATCH
}

Status Kernel::SysSleep(unsigned time)
{
	try
	{
		Sleep(time);
		return Status::Success;
	}
	SYSCALL_CATCH
}

Status Kernel::SysTerminateThread(unsigned handle)
{
	try
	{
		SYSCALL_CONVERT_HANDLE(handle, Thread*, t);
		//t->Terminate();
		return Status::Success;
	}
	SYSCALL_CATCH
}