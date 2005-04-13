/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Paging support
* Desktop Core Component
****************************************/

#include "mm.h"
#include "debug.h"
#include <rtl.h>
#include <io.h>
using namespace Kernel::Memory;

unsigned* mmFreeLargePages;
unsigned mmNumFreeLargePages;
unsigned* mmFreePages[1024];
unsigned mmNumFreePages;

extern "C" void* malloc(unsigned long n);
extern "C" void free(void* p);

void PageFault(unsigned error, unsigned address)
{
	if (error & 2)
		Kernel::Panic("Write access violation", address);
	else
		Kernel::Panic("Read access violation", address);
}

void Kernel::Memory::InitializeFreePages(unsigned memory)
{
	mmNumFreeLargePages = 0;
	mmNumFreePages = 0;
	mmFreeLargePages = (unsigned*)0xC0200000;
	unsigned start = 0x601000 + memory;
	start -= start % 4194304;
	for (unsigned i = start; i < memory * 1048576; i += 4194304)
		mmFreeLargePages[mmNumFreeLargePages++] = i;
}

unsigned* Kernel::Memory::AllocateLargePhysicalPage(int pages)
{
	if (mmNumFreeLargePages == 0)
		Panic("Out of physical memory");
	return (unsigned*)mmFreeLargePages[--mmNumFreeLargePages];
}

unsigned* Kernel::Memory::AllocatePhysicalPage(int pages)
{
	if (!mmNumFreePages)
	{
		unsigned* page = AllocateLargePhysicalPage();
		for (int i=0; i<1024; i++)
			mmFreePages[mmNumFreePages++] = page + (i*1024);
	}
	return (unsigned*)mmFreePages[--mmNumFreePages];
}

void Kernel::Memory::InitializePageTables()
{
	unsigned* ptr = (unsigned*)0xFFC00000;
	for (int i=0; i<768; i++)
		ptr[i] = 0x00401003 + i * 4096;
	for (int i=769; i<1023; i++)
		ptr[i] = 0;
	for (int i=1024; i<787456; i++)
		ptr[i] = 0;
	/*unsigned* ptr = (unsigned*)0xFFC00000;
	for (int i=0; i<768; i++)
		ptr[i] = 0x00401007 + i * 4096;
	for (int i=769; i<787456; i++)
		ptr[i] = 0;
	ptr[1023] = 0x400183;
	for (int i=0; i<768; i++)
		ptr[i] = 0;
	for (int i=769; i<1023; i++)
		ptr[i] = 0;
	__asm__ __volatile__ ("mov %%cr3, %%eax; mov %%eax, %%cr3": : :"eax");*/
}

unsigned* Kernel::Memory::AllocateLargeVirtualPage(int pages, Access rw)
{
	if (!pages)
		return 0;
	unsigned* ptr = (unsigned*)0xFFC00000;
	char buf[32];
	for (int i=769; i<1023; i++)
	{
		if ((ptr[i] & 1) == 0)
		{
			ptr[i] = (unsigned)AllocateLargePhysicalPage();
			ptr[i] |= rw | 0x181;
            return (unsigned*)(4194304*i);
		}
	}
	Panic("Out of virtual memory");
}

unsigned* Kernel::Memory::AllocateVirtualPage(int pages, Access rw)
{
	unsigned* ptr = (unsigned*)0xFFC01000;
	for (int i=1; i<768432; i++)
	{
		if ((ptr[i] & 1) == 0)
		{
			ptr[i] = (unsigned)AllocatePhysicalPage();
			ptr[i] |= rw | 5;
			unsigned newmem = 4096*i;
			//__asm__ __volatile__ ("mov %0, %%eax; invlpg (%%eax)": :"m"(newmem) :"eax");
			return (unsigned*)newmem;
		}
	}
	Panic("Out of virtual memory");
}

bool Kernel::Memory::AllocateVirtualPageAtAddress(unsigned address, int pages, Access rw)
{
	char buf[32];
	unsigned* ptr = (unsigned*)0xFFC01000;
	unsigned* ptr2 = (unsigned*)0xFFC00000;
	for (int i=address/4096; i<address/4096+pages; i++)
	{
		if ((ptr[i] & 1) == 0)
		{
			ptr[i] = (unsigned)AllocatePhysicalPage();
			ptr[i] |= rw | 5;
			unsigned newmem = address-address%4096;
			__asm__ __volatile__ ("mov %0, %%eax; invlpg (%%eax)": :"m"(newmem) :"eax");
			unsigned* addr = (unsigned*)newmem;
			/*for (int n=0; n<1024; n++)
				addr[n] = 0;*/
		}
	}
	return true;
}

void* operator new(size_t size)
{
   return malloc(size);
}

void operator delete(void* p)
{
	free(p);
}

void* Kernel::Memory::Allocate(unsigned long size)
{
	return malloc(size);
}

void Kernel::Memory::Free(void* ptr)
{
	free(ptr);
}

void Kernel::Memory::Copy(void* src, void* dest, unsigned size)
{
	unsigned char* d = (unsigned char*)dest;
	unsigned char* s = (unsigned char*)src;
	for (unsigned i=0; i<size; i++)
		d[i] = s[i];
}
