/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Virtual memory routines
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;
using namespace Kernel::Memory;

extern "C" void* malloc(unsigned long n);
extern "C" void* memalign(unsigned long a, unsigned long b);
extern "C" void free(void* p);
extern bool psHasFirstTaskRun;
unsigned sbrk_top;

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
	sbrk_top = 0xC0400000;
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
	{
		Panic("Allocate 0");
		return 0;
	}
	/*Object* c = Ob::Open("/System/Devices/Console");
	char b[32];
	Runtime::ToString(pages, b);
	c->Write(b);*/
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
			ptr = (unsigned*)(4194304*i);
			for (int z=0; z<0x100000; z++)
				ptr[z] = 0;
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
 */
unsigned* Kernel::Memory::AllocateVirtualMemory(unsigned oldSize, unsigned oldBase, Access rw)
{
	if (!oldSize)
		return (unsigned*)0;
	bool found = false;
	unsigned* pageDir = Ps::GetCurrentProcess()->pageDirectory;
	MemoryRange* mem;
	unsigned* pte;
	LinkedList* tables = Ps::GetCurrentProcess()->pageTables;
	LinkedList* mmap = Ps::GetCurrentProcess()->memoryMap;
	mmap->Reset();
	unsigned size = oldSize + (4096 - oldSize % 4096);
	unsigned base = oldBase - (oldBase % 4096);
	if (oldBase && !base)
		return 0;
	if (oldBase && (oldBase + oldSize) > (base + size))
		size += 4096;

	if (base)
	{
		while (mem = (MemoryRange*)mmap->CurrentItem())
		{
			if (mem->type == 0 && (mem->start <= base) && (mem->end >= (base + size)))
			{
				found = true;
				break;
			}
			mmap->Next();
		}
	}
	else
	{
		while (mem = (MemoryRange*)mmap->CurrentItem())
		{
			if (mem->type == 0 && (mem->end - mem->start) >= size)
			{
				base = mem->start;
				found = true;
				break;
			}
			mmap->Next();
		}
	}
	if (!found)
		return 0;

	for (int i=0; i<size; i+=4096)
	{
		if ((pageDir[(base + i)/0x400000] & 1) == 0)
		{
			unsigned pageTable = (unsigned)Memory::Allocate(4096, true);
			pageDir[(base + i)/0x400000] = (unsigned)VirtualToPhysical((void*)pageTable);
			pageDir[(base + i)/0x400000] |= 7;
			tables->AddItem(new PTE((void*)pageTable, VirtualToPhysical((void*)pageTable)));

			pte = (unsigned*)pageTable;
			for (int x=0; x<1024; x++)
				pte[x] = 0;
		}
		else
		{
			unsigned* physicalPTE = (unsigned*)(pageDir[(base + i)/0x400000] & 0xFFFFF000);
			tables->Reset();
			PTE* entry;
			pte = 0;
			while (entry = (PTE*)tables->CurrentItem())
			{
				if (entry->physicalAddress == physicalPTE)
				{
					pte = (unsigned*)entry->virtualAddress;
					break;
				}
				tables->Next();
			}
			if (!pte)
				Panic("Page table mismatch");
		}

		pte[((base+i)%0x400000)/0x1000] = (unsigned)AllocatePhysicalPage();
		pte[((base+i)%0x400000)/0x1000] |= rw | 5;
	}
		
	mmap->RemoveItem();
	if (mem->start < base)
		mmap->AddItem(new MemoryRange(0, mem->start, base));
	mmap->AddItem(new MemoryRange(1, base, base + size));
	if (mem->end > base + size)
		mmap->AddItem(new MemoryRange(0, base + size, mem->end));

	__asm__ __volatile__ ("mov %%cr3,%%eax; mov %%eax,%%cr3": : :"eax");
	
	for (unsigned* zero = (unsigned*)base; (unsigned)zero < base + size; zero++)
		*zero = 0;
	return (unsigned*)base;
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

void* mmap(void *start, size_t length, int prot , int flags, int fd, off_t offset)
{
	return AllocateLargeVirtualPage(length, ReadWrite);
}

int munmap(void *start, size_t length)
{
	if (length > 0)
		Panic("munmap", (unsigned)length);
	return 0;
}

void *memcpy(void *s1, const void *s2, size_t n)
{
	Copy((void*)s2, s1, n);
	return s1;
}

void *memset(void *s, int c, size_t n)
{
	FillBuffer(s, c, n);
	return s;
}

void* sbrk(int addr)
{
	if (addr < 0)
		return (void*)-1;
	else if (addr == 0)
		return (void*)sbrk_top;
	else
	{
		sbrk_top = (unsigned)AllocateLargeVirtualPage(1, ReadWrite) + 0x400000;
		return (void*)(sbrk_top - 0x400000);
	}
}

void* Kernel::Memory::Allocate(unsigned long size, bool align)
{
	if (align)
		return memalign(4096, size);
	else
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

void Kernel::Memory::FillBuffer(void* src, unsigned char c, unsigned size)
{
	unsigned char* b = (unsigned char*)src;
	for (unsigned i=0; i<size; i++)
		b[i] = c;
}

MemoryRange::MemoryRange(int type, unsigned start, unsigned end)
{
	this->type = type;
	this->start = start;
	this->end = end;
}
