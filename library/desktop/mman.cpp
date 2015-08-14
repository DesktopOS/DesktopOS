/****************************************
* Muon Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
* 
* Memory management (POSIX)
* Muon Core Library
****************************************/

#include <desktop.h>
using namespace Muon;

void *mmap(void *addr, size_t len, int prot, int flags, int fildes, off_t off)
{
	return AllocateVirtualMemory(len, 0, addr);
}

int munmap(void *addr, size_t len)
{
	return FreeVirtualMemory(addr, len);
}
