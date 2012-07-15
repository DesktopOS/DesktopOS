#include <io.h>
#include <process.h>
#include <syscall.h>
using namespace Kernel;

Status Kernel::SysCreateDriver(const char* name, int flags, unsigned* handle)
{
	try
	{
		/*File* h = new File(CreateDriver(name, flags));
		//GetCurrentProcess()->handles[h->GetHandle()] = h;
		*handle = h->GetHandle();*/
		return Status::Success;
	}
	SYSCALL_CATCH
}
