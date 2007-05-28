/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Physical memory routines
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

unsigned mmPhysicalPage[32768];
unsigned mmFreePhysicalMemory;
unsigned mmPhysicalMemory;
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
void Kernel::MiInitializeFreePages()
{
	for (int i=0; i<32; i++)			// First 4 megabytes of memory are used/reserved
		mmPhysicalPage[i] = 0xFFFFFFFF;
	for (int i=32; i<32768; i++)		// Remaining memory is free
		mmPhysicalPage[i] = 0;
	mmLowMemoryLocation = (void*)0xc0000600;
	mmFreePhysicalMemory = (mmPhysicalMemory - 4) * 0x100000;
}


void* Kernel::MmAllocatePhysicalMemory(unsigned size)
{
	unsigned tester;
	if (size <= 0x1000)
		size = RtlAlign(size, 0x1000);
	else if (size <= 0x2000)
		size = RtlAlign(size, 0x2000);
	else if (size <= 0x4000)
		size = RtlAlign(size, 0x4000);
	else if (size <= 0x8000)
		size = RtlAlign(size, 0x8000);
	else if (size <= 0x10000)
		size = RtlAlign(size, 0x10000);
	else
		size = RtlAlign(size, 0x20000);
	mmFreePhysicalMemory -= size;

	if (size <= 131072)
	{
		for (unsigned i = 0; i < mmPhysicalMemory * 8; i++)
		{
			if (mmPhysicalPage[i] != 0xFFFFFFFF)
			{
				if (size > 65536)
				{
					if (mmPhysicalPage[i] == 0)
					{
						mmPhysicalPage[i] = 0xFFFFFFFF;
						return (void*)(i * 131072);
					}
				}
				else if (size > 32768)
				{
					if ((mmPhysicalPage[i] & 0xFFFF) == 0)
					{
						mmPhysicalPage[i] |= 0xFFFF;
						return (void*)(i * 131072);
					}
					if ((mmPhysicalPage[i] & 0xFFFF0000) == 0)
					{
						mmPhysicalPage[i] |= 0xFFFF0000;
						return (void*)(i * 131072 + 65536);
					}
				}
				else if (size > 16384)
				{
					tester = 0xFF;
					for (int n=0; n<4; n++)
					{
						if ((mmPhysicalPage[i] & tester) == 0)
						{
							mmPhysicalPage[i] |= tester;
							return (void*)(i * 131072 + n * 32768);
						}
						tester <<= 8;
					}
				}
				else if (size > 8192)
				{
					tester = 0xF;
					for (int n=0; n<8; n++)
					{
						if ((mmPhysicalPage[i] & tester) == 0)
						{
							mmPhysicalPage[i] |= tester;
							return (void*)(i * 131072 + n * 16384);
						}
						tester <<= 4;
					}
				}
				else if (size > 4096)
				{
					tester = 3;
					for (int n=0; n<16; n++)
					{
						if ((mmPhysicalPage[i] & tester) == 0)
						{
							mmPhysicalPage[i] |= tester;
							return (void*)(i * 131072 + n * 8192);
						}
						tester <<= 2;
					}
				}
				else
				{
					tester = 1;
					for (int n=0; n<32; n++)
					{
						if ((mmPhysicalPage[i] & tester) == 0)
						{
							mmPhysicalPage[i] |= tester;
							return (void*)(i * 131072 + n * 4096);
						}
						tester <<= 1;
					}
				}
			}
		}
	}
	else
	{
		for (unsigned i = 0; i < mmPhysicalMemory * 8; i+=size/131072)
		{
			if (mmPhysicalPage[i] == 0)
			{
				unsigned start = i;
				for (; i < start + size / 131072; i++)
				{
					if (mmPhysicalPage[i] != 0)
						break;
				}
				if (i != start)
				{
					for (i = start; i < start + size / 131072; i++)
					{
						mmPhysicalPage[i] |= 0xFFFFFFFF;
					}
					return (void*)(start * 131072);
				}
			}
		}
	}
	mmFreePhysicalMemory += size;
	Panic("Out of physical memory");
}

int Kernel::MmFreePhysicalMemory(void* address, unsigned size)
{
	unsigned addr = (unsigned)address;
	if (size <= 0x1000)
		size = RtlAlign(size, 0x1000);
	else if (size <= 0x2000)
		size = RtlAlign(size, 0x2000);
	else if (size <= 0x4000)
		size = RtlAlign(size, 0x4000);
	else if (size <= 0x8000)
		size = RtlAlign(size, 0x8000);
	else if (size <= 0x10000)
		size = RtlAlign(size, 0x10000);
	else
		size = RtlAlign(size, 0x20000);
	unsigned tester, align;
	unsigned i = addr/131072;
	mmFreePhysicalMemory += size;

	if (size <= 131072)
	{
		if (size % 131072 == 0)
		{
			mmPhysicalPage[i] = 0;
		}
		else if (size % 65536 == 0)
		{
			tester = 0xFFFF0000;
			align = 131072;
			for (int n=0; n<2; n++, align /= 2)
			{
				if ((addr % align) == 0)
				{
					mmPhysicalPage[i] &= tester;
					return 0;
				}
				tester >>= 16;
			}
		}
		else if (size % 32768 == 0)
		{
			tester = 0xFF000000;
			align = 131072;
			for (int n=0; n<4; n++, align /= 2)
			{
				if ((addr % align) == 0)
				{
					mmPhysicalPage[i] &= tester;
					return 0;
				}
				tester >>= 8;
			}
		}
		else if (size % 16384 == 0)
		{
			tester = 0xF0000000;
			align = 131072;
			for (int n=0; n<8; n++, align /= 2)
			{
				if ((addr % align) == 0)
				{
					mmPhysicalPage[i] &= tester;
					return 0;
				}
				tester >>= 4;
			}
		}
		else if (size % 8192 == 0)
		{
			tester = 12;
			align = 131072;
			for (int n=0; n<16; n++, align /= 2)
			{
				if ((addr % align) == 0)
				{
					mmPhysicalPage[i] &= tester;
					return 0;
				}
				tester >>= 2;
			}
		}
		else
		{
			tester = 8;
			align = 131072;
			for (int n=0; n<32; n++, align /= 2)
			{
				if ((addr % align) == 0)
				{
					mmPhysicalPage[i] &= tester;
					return 0;
				}
				tester >>= 1;
			}
		}
	}
	else
	{
		for (unsigned i = addr/131072; i < size/131072; i++)
		{
			mmPhysicalPage[i] = 0;
		}
	}
	return -1;
}
