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

/*PageDirectory::PageDirectory(unsigned long* address)
{
	pageDirectory = address;
}

void PageDirectory::Initialize()
{
	for (int i = 0; i < 1024; i++)
		AddPageTable(i, (unsigned long*)0, Supervisor, Both, No);
}

void PageDirectory::AddPageTable(int page, unsigned long* table, PermissionLevel perm, ReadWrite rw, IsPresent present)
{
	pageDirectory[page] = (unsigned long)table;
	pageDirectory[page] = pageDirectory[page] | perm | rw | present;
}

unsigned long* PageDirectory::GetPageTable(unsigned long* address)
{
	int index = (unsigned long)address / 4194304;
	return (unsigned long*)(pageDirectory[index] & 0xFFFFF000);
}

unsigned long* PageDirectory::GetAddress()
{
	return pageDirectory;
}

PageTable::PageTable(unsigned long* address)
{
	pageTable = address;
}

void PageDirectory::SetPageTable(unsigned long* address, unsigned long* table, PermissionLevel perm, ReadWrite rw, IsPresent present)
{
	int p = (unsigned long)address / 4194304;
	pageDirectory[p] = (unsigned long)table;
	pageDirectory[p] |= perm | rw | present;
	write_cr3(read_cr3());
}

void PageTable::MapMemory(unsigned long address, unsigned int megabytes)
{
	unsigned int iterations = megabytes * 256;
	for (unsigned int i = 0; i < iterations; i++)
	{
		pageTable[i] = (address | Supervisor | Both | Yes);
		address += 4096;
	}
}

void PageTable::SetEntry(unsigned long* index, unsigned long* address, PermissionLevel perm, ReadWrite rw, IsPresent present)
{
	pageTable[(unsigned long)index/4096%1024] = ((unsigned long)address & 0xFFFFF000 | perm | rw | present);
}

void PageTable::Initialize()
{
	for (int i = 0; i < 1024; i++)
		pageTable[i] = 0;
}

unsigned long* PageTable::GetAddress()
{
	return pageTable;
}*/

void PageFault(unsigned error, unsigned address)
{
	if (error & 2)
		Kernel::Panic("Write access violation", address);
	else
		Kernel::Panic("Read access violation", address);
	/*unsigned long* address = read_cr2();
	PageDirectory pageDir(read_cr3());
	if (!pageDir.GetPageTable(address))
	{
		PageTable pageTable(MmAllocatePage());
		pageTable.Initialize();
		pageTable.SetEntry(address, MmAllocatePage());
		pageDir.SetPageTable(address, pageTable.GetAddress());
	}
	else
	{
		PageTable pageTable(pageDir.GetPageTable(address));
		pageTable.SetEntry(address, MmAllocatePage());
	}*/
}

void Kernel::Memory::InitializeFreePages(unsigned memory)
{
	mmNumFreeLargePages = 0;
	mmNumFreePages = 0;
	mmFreeLargePages = (unsigned*)0xC0200000;
	/*unsigned long start = 0x202000 + memory * 1024;
	start -= start % 4096;
	for (unsigned long i = start; i < memory * 1048576; i += 4096)
		mmFreePages[mmNumFreePages++] = i;*/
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
		for (int i=0; i<4194304; i+=4096)
			mmFreePages[mmNumFreePages++] = page + i;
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
}

unsigned* Kernel::Memory::AllocateLargeVirtualPage(int pages, Access rw)
{
	if (!pages)
		return 0;
	unsigned* ptr = (unsigned*)0xFFC00000;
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
	unsigned* ptr = (unsigned*)0xFFC00000;
	for (int i=0; i<768; i++)
	{
		if ((ptr[i] & 1) == 0)
		{
			ptr[i] = (unsigned)ptr+1024*(i+1);
			ptr[i] |= rw | 1;
			ptr[1024*(i+1)] = (unsigned)AllocatePhysicalPage();
			ptr[1024*(i+1)] |= rw | 1;
			for (int n=1024*(i+1)+1; n<1024*(i+1)+1024; n++)
				ptr[n] = 0;
			return (unsigned*)(4194304*i);
		}
		else
		{
			for (int n=1024*(i+1); n<1024*(i+1)+1024; n++)
			{
				if (!ptr[n])
				{
					ptr[n] = (unsigned)AllocatePhysicalPage();
					ptr[n] |= rw | 1;
					return (unsigned*)(4194304*i+n*4096);
				}
			}
		}
	}
	Panic("Out of virtual memory");
}

bool Kernel::Memory::AllocateVirtualPageAtAddress(unsigned address, int pages, Access rw)
{
	unsigned* ptr = (unsigned*)0xFFC01000;
	for (int i=address/4096; i<address/4096+pages; i++)
	{
		if (ptr[i] & 1)
		{
			return false;
		}
		ptr[i] = (unsigned)AllocatePhysicalPage();
		ptr[i] |= rw | 1;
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
