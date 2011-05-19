#include <memory.h>
#include <process.h>
#include <syscall.h>
using namespace Kernel;

Status Kernel::SysAllocateVirtualMemory(unsigned size, int flags, void* preferredBase, void* physicalBacking, unsigned process, void** address)
{
	try
	{
		// TODO: Convert process
		Object* p = 0;
		if (!(process && (p = GetObjectFromHandle(process)) && dynamic_cast<Process*>(p)))
		{
			p = 0;
		}
		*address = AllocateUserVirtualMemory(size, flags, preferredBase, physicalBacking, (Process*)p);
		return STATUS_OK;
	}
	SYSCALL_CATCH
}
