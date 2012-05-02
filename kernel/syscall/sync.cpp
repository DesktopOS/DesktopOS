#include <sync.h>
#include <syscall.h>
using namespace Kernel;

Status Kernel::SysCreateSemaphore(const char* name, int flags, CreateObjectMode::Enum createMode, int signaled, unsigned* handle)
{
	try
	{
		File* h = new File(CreateSemaphore(name, flags, createMode, signaled));
		//GetCurrentProcess()->handles[h->GetHandle()] = h;
		*handle = h->GetHandle();
		return STATUS_OK;
	}
	SYSCALL_CATCH
}
