/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Paging support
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

extern "C" void* malloc(unsigned long n);
extern "C" void free(void* p);

void PageFault(unsigned error, unsigned address)
{
	if ((error & 1) == 0 && Kernel::Ps::GetCurrentProcess())
	{
		if (address > 0xC0000000)
		{
			unsigned* sysPd = (unsigned*)0xC0110000;
			if (sysPd[address/0x400000] & 1)
			{
				unsigned* curPd = Kernel::Ps::GetCurrentProcess()->pageDirectory;
				curPd[address/0x400000] = sysPd[address/0x400000];
				return;
			}
		}
	}
	if (Kernel::Ps::GetCurrentProcess()->IsSystem())
	{
		if (error & 2)
			Kernel::Panic("Write access violation", address);
		else
			Kernel::Panic("Read access violation", address);
	}
	else
	{
		if (error & 2)
			Ps::Crash(Ps::GetCurrentProcess(), "Write access violation", address);
		else
			Ps::Crash(Ps::GetCurrentProcess(), "Read access violation", address);
	}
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
			if (Ps::GetCurrentProcess() && !Ps::GetCurrentProcess()->IsSystem())
			{
				unsigned* pd = Ps::GetCurrentProcess()->pageDirectory;
				pd[i] = ptr[i];
			}
            return (unsigned*)(4194304*i);
		}
	}
	Panic("Out of virtual memory");
}

unsigned* Kernel::Memory::AllocateVirtualPage(int pages, Access rw)
{
	if (!pages)
		return 0;
	unsigned* ptr = Ps::GetCurrentProcess()->pageDirectory;
	LinkedList* tbl = Ps::GetCurrentProcess()->pageTables;
	for (int i=0; i<768; i++)
	{
		if ((ptr[i] & 1) == 0)
		{
			unsigned pt = (unsigned)Memory::Allocate(8192);
			pt += 4096;
			pt &= 0xFFFFF000;
			ptr[i] = (unsigned)VirtualToPhysical((void*)pt);
			tbl->AddItem(new PTE((void*)pt, VirtualToPhysical((void*)pt)));
			ptr[i] |= 7;
			unsigned* pte = (unsigned*)pt;
			for (int x=1; x<1024; x++)
				pte[x] = 0;
			pte[0] = (unsigned)AllocatePhysicalPage();
			pte[0] |= rw | 5;
			Ps::GetThreadCount();
			return (unsigned*)(0x400000*i);
		}
		else
		{
			void* pt = (void*)(ptr[i] & 0xFFFFF000);
			tbl->Reset();
			PTE* entry;
			unsigned* pte = 0;
			while (entry = (PTE*)tbl->CurrentItem())
			{
				if (entry->physicalAddress == pt)
				{
					pte = (unsigned*)entry->virtualAddress;
					break;
				}
				tbl->Next();
			}
			if (!pte)
				Panic("Page table discrepancy");
			for (int n=0; n<1024; n++)
			{
				if ((pte[n] & 1) == 0)
				{
					pte[n] = (unsigned)AllocatePhysicalPage();
					pte[n] |= rw | 5;
					return (unsigned*)(0x400000*i+n*4096);
				}
			}
		}
	}
	Panic("Out of virtual memory");
}

bool Kernel::Memory::AllocateVirtualPageAtAddress(unsigned address, int pages, Access rw)
{
	unsigned* ptr = Ps::GetCurrentProcess()->pageDirectory;
	unsigned pt;
	unsigned* pte;
	for (int i=address/0x400000; i<=address/0x400000+pages/0x400; i++)
	{
		if (!ptr[i])
		{
			pt = (unsigned)Memory::Allocate(8192);
			pt += 4096;
			pt &= 0xFFFFF000;
			ptr[i] = (unsigned)VirtualToPhysical((void*)pt);
			ptr[i] |= 7;
			pte = (unsigned*)pt;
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
