/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Paging support
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel::Memory;

unsigned mmFreeLargePages[32];
unsigned mmNumFreeLargePages;
unsigned* mmFreePages[1024];
unsigned mmNumFreePages;
int mmPhysicalMemory;

extern "C" void* malloc(unsigned long n);
extern "C" void free(void* p);

void PageFault(unsigned error, unsigned address)
{
	if (error & 2)
		Kernel::Panic("Write access violation", address);
	else
		Kernel::Panic("Read access violation", address);
}

void Kernel::Memory::InitializeFreePages()
{
	mmNumFreeLargePages = 0;
	mmNumFreePages = 0;
	unsigned entry = 0;
	for (int i=0; i<=mmPhysicalMemory/32; i++)
		mmFreeLargePages[i] = 0;
	for (int i=1; i<mmPhysicalMemory/4; i++)
		mmFreeLargePages[i/32] |= Runtime::Power(2, i%32);
}

unsigned* Kernel::Memory::AllocateLargePhysicalPage(int pages)
{
	if (pages > 1)
		Panic("Contiguous physical memory allocations of over 4MB not currently supported");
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
	Panic("Out of physical memory");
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
	unsigned* ptr = (unsigned*)0xC0110000;
	for (int i=0; i<768; i++)
		ptr[i] = 0;
	for (int i=769; i<1024; i++)
		ptr[i] = 0;
	__asm__ __volatile__ ("mov %%cr3, %%eax; mov %%eax, %%cr3": : :"eax");
}

unsigned* Kernel::Memory::AllocateLargeVirtualPage(int pages, Access rw)
{
	if (!pages)
		return 0;
	unsigned* ptr = (unsigned*)0xC0110000;
	for (int i=769; i<1024; i++)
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
	unsigned* ptr = Ps::GetCurrentProcess()->pageDirectory;
	unsigned pt;
	unsigned* pte;
	for (int i=address/0x400000; i<=address/0x400000+pages/0x400; i++)
	{
		if (!ptr[i])
		{
			pt = (unsigned)Memory::Allocate(8192);
			Runtime::ToString(pt, buf, 16);
			Console* c = (Console*)Ob::Open("/Devices/Console");
			c->WriteLine(buf);
			pt += 4096;
			pt &= 0xFFFFF000;
			ptr[i] = (unsigned)VirtualToPhysical((void*)pt);
			ptr[i] |= 7;
			pte = (unsigned*)pt;
			pte += 0xC0000000;
			for (int x=0; x<1024; x++)
				pte[x] = 0;
		}
		pt = ptr[i] & 0xFFFFF000;
		pt += 0xC0000000;
		pte = (unsigned*)pt;
		if (pages/0x400 == 0)
		{
			for (int n=(address%0x400000)/0x1000; n<(address%0x400000)/0x1000+pages; n++)
			{
				pte[n] = (unsigned)AllocatePhysicalPage();
				pte[n] |= rw | 5;
			}
		}
		else
		{
			Panic("MmNotImplemented");
		}
	}
	__asm__ __volatile__ ("mov %%cr3,%%eax; mov %%eax,%%cr3": : :"eax");
	return true;
}

void* Kernel::Memory::VirtualToPhysical(void* address)
{
	unsigned adr = (unsigned)address;
	if (adr >= 0xC0000000)
	{
		unsigned* pd = (unsigned*)0xC0110000;
		return (void*)((pd[adr/0x400000] & 0xFFFFF000) + adr % 0x400000);
	}
	else
		Panic("MmNotImplemented");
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
