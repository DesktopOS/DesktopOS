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

Status Kernel::SysRead(int handle, char* buffer, fileoffset length, fileoffset start, fileoffset* retval)
{
	try
	{
		File* o = GetFileFromHandle(handle);
		*retval = o->Read(buffer, length, start);
		return STATUS_OK;
	}
	SYSCALL_CATCH
}

Status Kernel::SysWrite(int handle, const char* buffer, fileoffset length, fileoffset start, fileoffset* retval)
{
	try
	{
		File* o = GetFileFromHandle(handle);
		*retval = o->Write(buffer, length, start);
		return STATUS_OK;
	}
	SYSCALL_CATCH
}
