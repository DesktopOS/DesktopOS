#include <object.h>
#include <syscall.h>
using namespace Kernel;

Status Kernel::SysChangeDirectory(const char* path)
{
	try
	{
		ObChangeDirectory(path);
		return STATUS_OK;
	}
	SYSCALL_CATCH
}
