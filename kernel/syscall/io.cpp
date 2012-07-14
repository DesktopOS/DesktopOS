#include <io.h>
#include <process.h>
#include <syscall.h>
using namespace Kernel;

Status Kernel::SysControlDevice(unsigned handle, int code, int param1, int param2, int param3, int param4, int param5, int* ret)
{
	try
	{
		SYSCALL_CONVERT_HANDLE(handle, Device*, d);
		*ret = d->Control(code, param1, param2, param3, param4, param5);
		return STATUS_OK;
	}
	SYSCALL_CATCH
}

Status Kernel::SysCreateDriver(const char* name, int flags, unsigned* handle)
{
	try
	{
		/*File* h = new File(CreateDriver(name, flags));
		//GetCurrentProcess()->handles[h->GetHandle()] = h;
		*handle = h->GetHandle();*/
		return STATUS_OK;
	}
	SYSCALL_CATCH
}
