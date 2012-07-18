/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* Memory management (POSIX)
* Desktop Core Library
****************************************/

#include <memory.h>
#include <sys/mman.h>
using namespace Kernel;

void *mmap(void *addr, size_t len, int prot, int flags, int fildes, off_t off)
{
	if (len)
	{
        return Memory::AllocateKernelVirtual(len, Memory::Permissions::Read | Memory::Permissions::Write, Memory::KernelVirtualFlags::LargePages, addr);
	}

	return 0;
}

int munmap(void *addr, size_t len)
{
	//return FreeVirtualMemory(addr, len);
}
