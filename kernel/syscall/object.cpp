/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Object methods
*   Desktop Kernel Core Component
**********************************************************/
#include <object.h>
#include <process.h>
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

/*Status Kernel::SysCreate(int type, unsigned* handle, unsigned param1, unsigned param2, unsigned param3, unsigned param4, unsigned param5)
{
	try
	{
		File* h;
		switch (type)
		{
		case THREAD:
			{
				Process* parent = GetCurrentProcess();
				if (param2)
				{
					Process* p;
					if ((p = (Process*)GetObjectFromHandle(param2)) && p->type == PROCESS)
						parent = p;
				}
				h = new File(new Thread((void(*)())param1, parent, param3, (ThreadPriority)param4, (void(*)())param5));
				break;
			}
		case TIMER:
			h = new File(new Timer((char*)param1, param2, param3));
			break;
		case EVENT:
			h = new File(new Event((char*)param1, param2, param3));
			break;
		case SEMAPHORE:
			h = new File(new Semaphore((char*)param1, param2, param3));
			break;
		case MAPPING:
			{
				Object* o = (Object*)GetObjectFromHandle(param2);
				if (!o)
					o = 0;
				h = new File(new Mapping((const char*)param1, o, param3, param4));
				break;
			}
		}
		GetCurrentProcess()->handles[h->GetHandle()] = h;
		*handle = h->GetHandle();
		return STATUS_OK;
	}
	SYSCALL_CATCH
}*/

Status Kernel::SysCreateObject(const char* name, int flags, CreateObjectMode::Enum createMode, unsigned* handle)
{
	try
	{
		/*File* h = new File(CreateObject(name, flags, createMode));
		GetCurrentProcess()->handles[h->GetHandle()] = h;
		*handle = h->GetHandle();*/
		return STATUS_OK;
	}
	SYSCALL_CATCH
}

Status Kernel::SysGetCurrentDirectory(char* path)
{
	try
	{
		//GetCurrentProcess()->GetWorkingDirectory(path);
		return STATUS_OK;
	}
	SYSCALL_CATCH
}

Status Kernel::SysRead(unsigned handle, char* buffer, fileoffset length, fileoffset start, fileoffset* retval)
{
	try
	{
		File* o = GetFileFromHandle(handle);
		*retval = o->Read(buffer, length, start);
		return STATUS_OK;
	}
	SYSCALL_CATCH
}

Status Kernel::SysWrite(unsigned handle, const char* buffer, fileoffset length, fileoffset start, fileoffset* retval)
{
	try
	{
		File* o = GetFileFromHandle(handle);
		*retval = o->Write(buffer, length, start);
		return STATUS_OK;
	}
	SYSCALL_CATCH
}
