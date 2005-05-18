/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Virtual memory routines
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;
using namespace Kernel::Memory;

extern "C" void* malloc(unsigned long n);
extern "C" void free(void* p);

/**
 * Handles the pagefault interrupt. If the fault is due to a memory access
 * violation in the kernel, this will panic the operating system. If there is
 * an access violation in a usermode program, the process fault handler is
 * called to handle it. If there is a fault because of a usermode application
 * attempting to access a valid kernel page that is not present in its page
 * directory, it is mapped in.
 *
 * Parameters:
 *	error - error code passed by the processor
 *	address - memory address that was being accessed
 *
 * Operates with interrupts disabled.
 */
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

/**
 * Initializes the system page directory. Sets all entries to "not present"
 * except for the space at 0xC0000000, which is mapped to physical address 0.
 */
void Kernel::Memory::InitializePageTables()
{
	unsigned* ptr = (unsigned*)0xC0110000;
	for (int i=0; i<768; i++)
		ptr[i] = 0;
	for (int i=769; i<1024; i++)
		ptr[i] = 0;
	__asm__ __volatile__ ("mov %%cr3, %%eax; mov %%eax, %%cr3": : :"eax");
}

/**
 * Allocates a large 4MB virtual page, backed by a large physical page. This is
 * used for kernel memory allocations.
 *
 * Parameters:
 *	pages - number of pages to allocate
 *	rw - access control; specifies whether the page is read-only or read/write
 *
 * Returns a pointer to the beginning of the virtual memory block. Returns 0 if
 * the memory could not be allocated.
 *
 * TODO: Allocations > 1 page
 */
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
	return 0;
}

/**
 * Allocates a 4KB virtual page, backed by a physical page. This is used for
 * usermode memory allocations.
 *
 * Parameters:
 *	pages - number of pages to allocate
 *	rw - access control; specifies whether the page is read-only or read/write
 *
 * Returns a pointer to the beginning of the virtual memory block. Returns 0 if
 * the memory could not be allocated.
 *
 * TODO: Allocations > 1 page
 */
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
	return 0;
}

/**
 * Allocates a series of virtual pages, starting at a specific address. Works
 * even if some of the pages in the range were previously mapped.
 *
 * Parameters:
 *	address - starting address
 *	pages - number of pages to allocate
 *	rw - specifies whether the pages are read/write or read-only
 *
 * Returns the status of the allocation, which can be:
 *	OK - successful allocation
 *
 * TODO: Handle other page value possibilities and return codes
 */
Status Kernel::Memory::AllocateVirtualPageAtAddress(unsigned address, int pages, Access rw)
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
	return OK;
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

void* operator new[](size_t size)
{
   return malloc(size);
}

void operator delete(void* p)
{
	free(p);
}

void operator delete[](void* p)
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
