/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Paging support (i386 specific)
* Desktop Core Component
****************************************/

#include "mm.h"
using namespace Kernel;

unsigned long* mmFreePages[1024];
unsigned long mmNumFreePages;

void Kernel::MmInitializeFreePages()
{
	mmNumFreePages = 0;
	for (int i = 0x300000; i < 0x3FF000; i += 4096)
	{
		mmFreePages[mmNumFreePages++] = (unsigned long*)i;
	}
}

unsigned long* Kernel::MmAllocatePage()
{
	return mmFreePages[--mmNumFreePages];
}
