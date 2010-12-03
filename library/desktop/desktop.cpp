/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* System call
* Desktop Core Library
****************************************/

#include <desktop.h>
using namespace Desktop;

unsigned long param[8];
unsigned long retval;


Status Desktop::Delete(char* filename)
{
	param[0] = (unsigned)filename;
	SYSCALL(OB_DELETE);
	return (Status)retval;
}

void Desktop::Debug(const char* message, unsigned num)
{
	param[0] = (unsigned)message;
	param[1] = num;
	SYSCALL(DEBUG);
}

Status Desktop::GetError()
{
	SYSCALL(PS_GET_ERROR);
	return (Status)retval;
}

unsigned Desktop::GetUptime()
{
	SYSCALL(KE_GET_UPTIME);
	return retval;
}

Status Desktop::Mount(Object* image, const char* directory, const char* filesystem)
{
	param[0] = (unsigned)(image ? image->handle : 0);
	param[1] = (unsigned)directory;
	param[2] = (unsigned)filesystem;
	SYSCALL(OB_MOUNT);
	return (Status)retval;
}

Object* Desktop::Open(const char* path, int mode, int flags)
{
	int handle, type;
	param[0] = (unsigned)path;
	param[1] = mode;
	param[2] = (unsigned)flags;
	param[3] = (unsigned)&type;
	SYSCALL(OB_OPEN);
	handle = retval;

	if (FAILURE(handle)) {
		SetError((Status)handle);
		return 0;
	}

	switch (type)
	{
	case DEVICE:
		return new Device(handle);
	case EVENT:
		return new Event(handle);
	case THREAD:
		return new Thread(handle);
	case TIMER:
		return new Timer(handle);
	case PROCESS:
		return new Process(handle);
	case SEMAPHORE:
		return new Semaphore(handle);
	case MAPPING:
		return new Mapping(handle);
	default:
		return new Object(handle);
	}
}

void* Desktop::AllocateVirtualMemory(unsigned size, Flags flags, void* preferredBase, void* physicalBacking, Process* process)
{
	void* address;
	param[0] = size;
	param[1] = flags;
	param[2] = (unsigned)preferredBase;
	param[3] = (unsigned)physicalBacking;
	param[4] = (process ? process->handle : 0);
	param[5] = (unsigned)&address;
	SYSCALL(MM_ALLOCATE_VIRTUAL_MEMORY);
	return address;
}

int Desktop::FreeVirtualMemory(void* address, unsigned size, Process* process)
{
	param[0] = (unsigned)address;
	param[1] = size;
	param[2] = (process ? process->handle : 0);
	SYSCALL(MM_FREE_VIRTUAL_MEMORY);
	return retval;
}

void* operator new(std::size_t size) throw (std::bad_alloc)
{
	return malloc(size);
}

void* operator new[](std::size_t size) throw (std::bad_alloc)
{
	return malloc(size);
}

void operator delete(void* p) throw()
{
	free(p);
}

void operator delete[](void* p) throw()
{
	free(p);
}

Status Desktop::LoadLibrary(char* name)
{
	param[0] = (unsigned)name;
	param[1] = LIBRARY;
	SYSCALL(PS_LOAD_LIBRARY);
	return (Status)retval;
}

void Desktop::Sleep(unsigned time)
{
	param[0] = time;
	SYSCALL(PS_SLEEP);
}

void Desktop::GetCurrentDirectory(char* path)
{
	param[0] = (unsigned)path;
	SYSCALL(OB_GET_CURRENT_DIRECTORY);
}

extern "C" void _init();

void Desktop::GetCurrentTime(Time* time)
{
	_init();
	throw Exception();
	param[0] = (unsigned)time;
	SYSCALL(KE_GET_CURRENT_TIME);
}

void Desktop::GetFullPath(char* fullPath, const char* relativePath)
{
	param[0] = (unsigned)fullPath;
	param[1] = (unsigned)relativePath;
	SYSCALL(OB_GET_FULL_PATH);
}

void Desktop::GetSystemInformation(SystemInfo* info)
{
	param[0] = (unsigned)info;
	SYSCALL(KE_GET_SYSTEM_INFORMATION);
}

unsigned Desktop::GetVersion(Version* version)
{
	param[0] = (unsigned)version;
	SYSCALL(KE_GET_VERSION);
	return retval;
}

Status Desktop::ChangeDirectory(char* path)
{
	param[0] = (unsigned)path;
	SYSCALL(OB_CHANGE_DIRECTORY);
	return (Status)retval;
}

void* Desktop::ResolveSymbol(char* name)
{
	param[0] = (unsigned)name;
	SYSCALL(PS_RESOLVE_SYMBOL_BY_NAME);
	return (void*)retval;
}

Status Desktop::SetError(Status error)
{
	param[0] = error;
	SYSCALL(PS_SET_ERROR);
	return (Status)retval;
}

Status Desktop::Shutdown()
{
	SYSCALL(KE_SHUTDOWN);
	return (Status)retval;
}

void Desktop::ThreadStartup(void (*main)())
{
	main();
	GetCurrentThread()->Terminate();
}

char* Desktop::ToUppercase(char* dest, const char* src)
{
	int i = 0;
	while (src[i])
	{
		if (src[i] >= 'a' && src[i] <= 'z')
			dest[i] = src[i] - 32;
		else
			dest[i] = src[i];
		i++;
	}
	dest[i] = 0;
	return dest;
}

int Desktop::WaitForMultipleObjects(int num, Object* objs[], bool waitAll, int timeout)
{
	unsigned* objectHandles = new unsigned[num];
	for (int i = 0; i < num; i++)
		objectHandles[i] = objs[i]->handle;
	param[0] = num;
	param[1] = (unsigned)objectHandles;
	param[2] = waitAll;
	param[3] = timeout;
	SYSCALL(OB_WAIT_FOR_MULTIPLE_OBJECTS);
	delete [] objectHandles;
	return retval;
}

void Desktop::Yield()
{
	SYSCALL(PS_YIELD);
}
