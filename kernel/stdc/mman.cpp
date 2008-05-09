/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2008 Andrew Harper
* 
* Memory management (POSIX)
* Desktop Core Library
****************************************/

#include <kernel.h>
#include <sys/mman.h>
using namespace Kernel;

void *mmap(void *addr, size_t len, int prot, int flags, int fildes, off_t off)
{
	return MmAllocateVirtualKernelMemory(len, 0, addr);
}

int munmap(void *addr, size_t len)
{
	return MmFreeVirtualMemory(addr, len);
}
