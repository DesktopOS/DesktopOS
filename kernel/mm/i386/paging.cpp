/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Paging support (i386 specific)
* Desktop Core Component
****************************************/

#include "mm.h"
using namespace Kernel::Memory;

void Physical::InitializeFreePages()
{
	for (int i = 4194304; i < 8388608; i += 4096)
	{
		__asm__ __volatile__ ("push %0": :"r"(i));
	}
}

unsigned long* Physical::AllocatePage()
{
	unsigned long address;
	__asm__ __volatile__ ("pop %0": "=r"(address));
	return (unsigned long*)address;
}
