/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Physical memory routines
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;
using namespace Kernel::Memory;

unsigned mmFreeLargePages[32];
unsigned mmNumFreeLargePages;
unsigned* mmFreePages[1024];
unsigned mmNumFreePages;
int mmPhysicalMemory;
void* mmLowMemoryLocation;


void* Kernel::MmAllocateLowMemory(int size)
{
	void* ret = mmLowMemoryLocation;
	mmLowMemoryLocation = (void*)((unsigned)mmLowMemoryLocation + size);
	return ret;
}

/**
 * Initializes the free physical page lists. Gets amount of physical memory
 * from mmPhysicalMemory.
 */
void Kernel::Memory::InitializeFreePages()
{
	mmNumFreeLargePages = 0;
	mmNumFreePages = 0;
	mmLowMemoryLocation = (void*)0xc0000600;
	unsigned entry = 0;
	for (int i=0; i<=mmPhysicalMemory/32; i++)
		mmFreeLargePages[i] = 0;
	for (int i=1; i<mmPhysicalMemory/4; i++)
		mmFreeLargePages[i/32] |= Runtime::Power(2, i%32);
}

/**
 * Allocates a large 4MB physical page, which are used in the kernel.
 *
 * Parameters:
 *	pages - number of pages to allocate
 *
 * Returns a pointer to the beginning of the physical page block that has been
 * allocated. If no pages were available, returns 0.
 *
 * TODO: Allocations > 1 page
 */
unsigned* Kernel::Memory::AllocateLargePhysicalPage(int pages)
{
	for (int i=0; i<=mmPhysicalMemory/32; i++)
	{
		if (mmFreeLargePages[i])
		{
			for (int n=0; n<32; n++)
			{
				if (mmFreeLargePages[i] & Runtime::Power(2, n))
				{
					mmFreeLargePages[i] ^= Runtime::Power(2, n);
					return (unsigned*)((i*32+n)*0x400000);
				}
			}
		}
	}
	Panic("Out of memory");
	return 0;
}

/**
 * Allocates a 4KB physical page, which are used for usermode programs.
 *
 * Parameters:
 *	pages - number of pages to allocate
 *
 * Returns a pointer to the beginning of the physical page block that has been
 * allocated. If no pages were available, returns 0.
 *
 * TODO: Allocations > 1 page
 */
unsigned* Kernel::Memory::AllocatePhysicalPage(int pages)
{
	if (!mmNumFreePages)
	{
		unsigned* page = AllocateLargePhysicalPage();
		if (!page)
			return 0;
		for (int i=0; i<1024; i++)
			mmFreePages[mmNumFreePages++] = page + (i*1024);
	}
	return (unsigned*)mmFreePages[--mmNumFreePages];
}
