/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* Virtual memory routines
* Desktop Core Component
****************************************/

#include <algorithm>
#include <debug.h>
#include <exceptions.h>
#include <kernel.h>
#include <malloc.h>
#include <map>
#include <memory.h>
#include <process.h>
#include <runtime.h>
using namespace Kernel;
using namespace Kernel::Private;
using namespace std;


extern bool psHasFirstTaskRun;
unsigned* mmKernelPageDir = (unsigned*)0xC0110000;
unsigned* mmPhysicalToVirtualPT = (unsigned*)0xC010F000;

#define PRESENT			1
#define READ_WRITE		2
#define WRITE_VIOLATION	2
#define USERMODE		4
#define LARGE			128
#define GLOBAL			256
#define FULL			512


bool MiVoidCompare::operator() (void* const p1, void* const p2) const
{
	return (unsigned*)p1 < (unsigned*)p2;
}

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
void Kernel::PageFault(unsigned error, unsigned address)
{
	if (address >= 0xC0000000)											//Kernel-mode page
	{
		if ((error & PRESENT) == 0)										//Page not present
		{
			//Page is present in global kernel page directory
			if (Kernel::GetCurrentProcess() && (mmKernelPageDir[address/0x400000] & PRESENT))
			{
				unsigned* curPd = Kernel::GetCurrentProcess()->pageDirectory;
				curPd[address/0x400000] = mmKernelPageDir[address/0x400000];		//Copy entry to current process's page directory
				return;
			}
			else
			{
				if (error & USERMODE)									//User-mode program caused the violation
					CrashProcess(GetCurrentProcess(), "Memory access violation (KP)", address);
				else
					Kernel::Panic("Memory access violation (KP)", address);	//Kernel or driver caused violation
			}
		}
		else if (error & USERMODE)										//User-mode accessed kernel memory
		{
			if (mmKernelPageDir[address/0x400000] & USERMODE)			//However, it should have been allowed
			{
				if (error & WRITE_VIOLATION)							//Wrote to a read-only page
					CrashProcess(GetCurrentProcess(), "Write access violation (KUW)", address);
				else													//Unknown error
					CrashProcess(GetCurrentProcess(), "Unknown access violation (KU)", address);
			}
			else														//Kernel-mode only page
			{
				CrashProcess(GetCurrentProcess(), "Memory access violation (K)", address);
			}
		}
		else															//Kernel-mode violation
		{
			if (error & WRITE_VIOLATION)
				Kernel::Panic("Write access violation (KW)", address);
			else
				Kernel::Panic("Unknown access violation (K)", address);
		}
	}
	else																//User-mode memory range
	{
		MemoryRange* mem = MiFindMemoryRange((void*)address);
		if (!mem)
		{
			if (error & USERMODE)
			{
				if (error & WRITE_VIOLATION)
					CrashProcess(GetCurrentProcess(), "Write access violation (U)", address);
				else
					CrashProcess(GetCurrentProcess(), "Read access violation (U)", address);
			}
			else
			{
				if (error & WRITE_VIOLATION)
					Kernel::Panic("Write access violation (U)", address);
				else
					Kernel::Panic("Read access violation (U)", address);
			}
		}

		if ((error & PRESENT) == 0)								//Page not present
		{
			unsigned* pageDir = GetCurrentProcess()->pageDirectory;
			if (pageDir[address/0x400000] & PRESENT)
			{
				unsigned* physicalPTE = (unsigned*)(pageDir[address/0x400000] & 0xFFFFF000);
				map<void*,void*,MiVoidCompare>::iterator entry = GetCurrentProcess()->pageTables.find(physicalPTE);
				if (entry == GetCurrentProcess()->pageTables.end())
					CrashProcess(GetCurrentProcess(), "Memory tables corrupted (PTE)");
				unsigned* pte = (unsigned*)entry->second;
				pte[(address%0x400000)/0x1000] |= (unsigned)AllocatePhysicalMemory() | PRESENT;
				__asm__ __volatile__ ("mov %%cr3,%%eax; mov %%eax,%%cr3": : :"eax");
				for (unsigned* zero = (unsigned*)address; (unsigned)zero < address + 0x1000; zero++)
					*zero = 0;
				return;
			}
			else
			{
				if (error & USERMODE)
				{
					if (error & WRITE_VIOLATION)
						CrashProcess(GetCurrentProcess(), "Write access violation (D)", address);
					else
						CrashProcess(GetCurrentProcess(), "Read access violation (D)", address);
				}
				else
				{
					if (error & WRITE_VIOLATION)
						Kernel::Panic("Write access violation (D)", address);
					else
						Kernel::Panic("Read access violation (D)", address);
				}
			}
		}
		else if (error & WRITE_VIOLATION)
		{
			if (error & USERMODE)
				CrashProcess(GetCurrentProcess(), "Write access violation", address);
			else
				Kernel::Panic("Write access violation", address);
		}
		else
		{
			if (error & USERMODE)
				CrashProcess(GetCurrentProcess(), "Unknown access violation", address);
			else
				Kernel::Panic("Unknown access violation", address);
		}

		CrashProcess(GetCurrentProcess(), "Memory tables corrupted (range)", address);
	}
}


/**
 * Initializes the system page directory. Sets all entries to "not present"
 * except for the space at 0xC0000000, which is mapped to physical address 0.
 */
void Kernel::InitializePageTables()
{
	//
	// Clear out the entries for all pages except for the 4 MB page at 0xC0000000,
	// which is the kernel base, and 0xFFC00000, which is the memory area for
	// mapped physical pages.
	//
	DbgPrintf("Initializing page tables");
	for (int i = 0; i < 1024; i++)
	{
		if (i != 768)
		{
			mmKernelPageDir[i] = 0;
		}
		mmPhysicalToVirtualPT[i] = 0;
	}

	mmKernelPageDir[1023] = reinterpret_cast<unsigned>(mmPhysicalToVirtualPT) - 0xC0000000;
	mmKernelPageDir[1023] |= PRESENT | READ_WRITE | GLOBAL | FULL;

	// Flush the TLB.
	__asm__ __volatile__ ("mov %%cr3, %%eax; mov %%eax, %%cr3": : :"eax");
}

int Kernel::FreeVirtualMemory(void* address, unsigned size, Process* process)
{
	if (!size || !address)
		return -1;

	unsigned largeSize = Align(size, 0x400000);
	unsigned largeBase = (unsigned)address / 0x400000 * 0x400000;
	unsigned largeBaseIndex = largeBase / 0x400000;
	unsigned largeSizeIndex = largeSize / 0x400000;

	size = Align(size, 0x1000);
	//unsigned base = (unsigned)address / 0x1000 * 0x1000;
	//unsigned baseIndex = base / 0x1000;
	//unsigned sizeIndex = size / 0x1000;

	void* physBack = 0;

	// Kernel memory
	if ((unsigned)address >= 0xC0000000)
	{
		// Clear master kernel page directory, and free physical pages
		for (unsigned i=largeBaseIndex; i<(largeBaseIndex + largeSizeIndex); i++)
		{
			if (mmKernelPageDir[i] & LARGE)
			{
				physBack = (void*)(mmKernelPageDir[i] & 0xFFC00000);
				if (physBack)
				{
					FreePhysicalMemory(physBack, 0x400000);
				}
				mmKernelPageDir[i] = 0;
			}
			else
				Panic("Small kernel pages are unsupported", (unsigned)address, size);
		}

		// Clear entries from process page directories
		TreeIterator* procs = new TreeIterator(Open("/System/Processes"));
		Process* proc;
		procs->Reset();
		while ((proc = (Process*)procs->GetNextChild()))
		{
			proc->memoryLock->Wait();
			for (unsigned i=largeBaseIndex; i<(largeBaseIndex + largeSizeIndex); i++)
			{
				proc->pageDirectory[i] = 0;
			}
			proc->memoryLock->Release();
		}
		return 0;
	}

	// User memory
	else
	{
		/*if (!process)
			process = GetCurrentProcess();
		unsigned* pageDir = process->pageDirectory;
		process->memoryLock->Wait();

		MiRemoveMemoryRange(size, address, process);
		for (unsigned i=0; i<size; i+=4096)
		{
			if (pageDir[(base + i)/0x400000] & PRESENT)
			{
				pageDir[(base + i)/0x400000] = (unsigned)MmVirtualToPhysical(pageTable);
				pageDir[(base + i)/0x400000] |= PRESENT | USERMODE | READ_WRITE;
				process->pageTables.push_back(new PTE((void*)pageTable, MmVirtualToPhysical((void*)pageTable)));
				pte = (unsigned*)pageTable;
				for (int x=0; x<1024; x++)								//Clear the page table entries
					pte[x] = 0;
			}
			else
			{
				unsigned* physicalPTE = (unsigned*)(pageDir[(base + i)/0x400000] & 0xFFFFF000);
				list<PTE*>::iterator entry = ptrfind(process->pageTables.begin(), process->pageTables.end(), physicalPTE);
				if (entry == process->pageTables.end())
					CrashProcess(process, "Memory tables corrupted");
				pte = (unsigned*)((*entry)->virtualAddress);
			}

			if (((flags & SHARED) == 0) && ((flags & IMMEDIATE_ALLOCATION) || physical))
			{
				if (physical)
				{
					pte[((base+i)%0x400000)/0x1000] = physical | PRESENT | USERMODE;
					physical += 4096;
				}
				else
					pte[((base+i)%0x400000)/0x1000] = (unsigned)MmAllocatePhysicalMemory() | PRESENT | USERMODE;
				//Debug("AllocatePhysical: ", pte[((base+i)%0x400000)/0x1000]);
				flags |= ALLOCATED;
			}
			else if (flags & SHARED)
			{
				unsigned* physicalPTE = (unsigned*)(sharedDir[((unsigned)map->base + i)/0x400000] & 0xFFFFF000);
				list<PTE*>::iterator entry = ptrfind(map->originalProcess->pageTables.begin(), map->originalProcess->pageTables.end(), physicalPTE);
				if (entry == map->originalProcess->pageTables.end())
					CrashProcess(process, "Memory tables corrupted (Shared PTE)");
				unsigned* mapPte = (unsigned*)((*entry)->virtualAddress);
				pte[((base+i)%0x400000)/0x1000] |= (mapPte[(((unsigned)map->base + i)%0x400000)/0x1000] & 0xFFFFF000) | PRESENT | USERMODE;
				flags |= ALLOCATED;
			}
			else
				pte[((base+i)%0x400000)/0x1000] = USERMODE;
			if ((flags & READ_ONLY) == 0)
				pte[((base+i)%0x400000)/0x1000] |= READ_WRITE;
		}

		process->memoryLock->Release();*/
		return -1;
	}

	return -1;
}

unsigned Kernel::PrvSmallVirtualKernelPageHelper(unsigned base, unsigned size, bool doAllocation, int permissions, int flags)
{
	unsigned firstPDE = base / 0x400000;
	unsigned lastPDE = (base + size - 1) / 0x400000;
	lastPDE = min<int>(lastPDE, 1022);

	// Do some initial shallow checking to see if we find a full PDE.
	if (!doAllocation)
	{
		for (unsigned i = firstPDE; i <= lastPDE; i++)
		{
			if (mmKernelPageDir[i] & FULL)
			{
				return (i + 1) * 0x400000;
			}
		}
	}

	unsigned* processPageDir = mmKernelPageDir;
	if (GetCurrentProcess() && !GetCurrentProcess()->IsSystem())
	{
		processPageDir = GetCurrentProcess()->pageDirectory;
	}

	for (unsigned i = firstPDE; i <= lastPDE; i++)
	{
		// If the entire 4 MB set is free, no need to do further checking on it.
		if (!doAllocation && !(mmKernelPageDir[i] & PRESENT))
		{
			continue;
		}

		// Allocate the page table (if needed), and map it.
		unsigned* pt;
		if (!(mmKernelPageDir[i] & PRESENT))
		{
			void* physical = AllocatePhysicalMemory(0x1000);
			pt = static_cast<unsigned*>(MapPhysicalMemory(physical));
			for (unsigned n = 0; n < 1024; n++)
			{
				pt[n] = 0;
			}
			processPageDir[i] = mmKernelPageDir[i] = reinterpret_cast<unsigned>(physical);
			processPageDir[i] = mmKernelPageDir[i] |= PRESENT | READ_WRITE;
		}
		else
		{
			pt = static_cast<unsigned*>(MapPhysicalMemory(reinterpret_cast<void*>(mmKernelPageDir[i] & 0xFFFFF000)));
		}

		//
		// If this is the first PDE, make sure the base is starting at the
		// correct place within the page table.
		//
		unsigned n = 0;
		if (i == firstPDE)
		{
			n = base % 0x400000 / 0x1000;
		}

		//
		// If this is the last PDE, make sure the PTEs are only checked up to
		// the correct point.
		//
		unsigned limit = 1023;
		if (i == lastPDE)
		{
			limit = (base + size - 1) % 0x400000 / 0x1000;
		}

		// Check each PTE to see whether or not the page is present.
		for (; n <= limit; n++)
		{
			if (doAllocation)
			{
				pt[n] = reinterpret_cast<unsigned>(AllocatePhysicalMemory(0x1000));
				pt[n] |= PRESENT;

				if ((permissions & WRITE))
				{
					pt[n] |= READ_WRITE;
				}

				if (flags & ALLOCATE_ALLOW_USERMODE)
				{
					pt[n] |= USERMODE;
				}

				if (flags & ALLOCATE_GLOBAL_CACHE)
				{
					pt[n] |= GLOBAL;
				}
			}
			else
			{
				if (pt[n] & PRESENT)
				{
					UnmapPhysicalMemory(pt);
					return i * 0x400000 + (n + 1) * 0x1000;
				}
			}
		}

		if (doAllocation)
		{
			bool full = true;
			for (int n = 0; n < 1024; n++)
			{
				if (!(pt[n] & PRESENT))
				{
					full = false;
					break;
				}
			}

			if (full)
			{
				processPageDir[i] = mmKernelPageDir[i] |= FULL;
			}
		}

		UnmapPhysicalMemory(pt);
	}

	return 0;
}

void* Kernel::AllocateKernelVirtualMemory(unsigned size, int permissions, int flags, void* preferredBase)
{
	unsigned base = reinterpret_cast<unsigned>(preferredBase);
	if (!size || (base && (base < 0xC0000000)))
	{
		throw InvalidParameterException();
	}

	// Round base down to appropriate boundary, and size up to a page boundary.
	if (flags & ALLOCATE_LARGE_PAGES)
	{
		base &= 0xFFC00000;
		size = AlignToBoundaryUp(size, 0x400000, 0x400000);
	}
	else
	{
		base &= 0xFFFFF000;
		size = AlignToBoundaryUp(size, 0x1000, 0x1000);
	}

	unsigned* processPageDir = mmKernelPageDir;
	if (GetCurrentProcess() && !GetCurrentProcess()->IsSystem())
	{
		processPageDir = GetCurrentProcess()->pageDirectory;
	}

	DisabledInterruptsRegion dir;

	// If a base is specified, then see if that memory range is free.
	if (base)
	{
		if (flags & ALLOCATE_LARGE_PAGES)
		{
			// Loop through each PDE for the allocation range to see if any are already allocated.
			for (unsigned i = base / 0x400000; i < (base + size) / 0x400000; i++)
			{
				if (mmKernelPageDir[i] & PRESENT)
				{
					goto akvmFailed;
				}
			}

			// If this point was reached, then the entire memory range is available.
			for (unsigned i = base / 0x400000; i < (base + size) / 0x400000; i++)
			{
				processPageDir[i] = mmKernelPageDir[i] = (unsigned)AllocatePhysicalMemory(0x400000);
				processPageDir[i] = mmKernelPageDir[i] |= PRESENT | LARGE | FULL;

				if ((permissions & WRITE))
				{
					processPageDir[i] = mmKernelPageDir[i] |= READ_WRITE;
				}

				if (flags & ALLOCATE_ALLOW_USERMODE)
				{
					processPageDir[i] = mmKernelPageDir[i] |= USERMODE;
				}

				if (flags & ALLOCATE_GLOBAL_CACHE)
				{
					processPageDir[i] = mmKernelPageDir[i] |= GLOBAL;
				}
			}
		}
		else
		{
			// Small pages were requested.
			if (PrvSmallVirtualKernelPageHelper(base, size, false, permissions, flags))
			{
				goto akvmFailed;
			}

			// The memory range is available, so allocate it this time.
			PrvSmallVirtualKernelPageHelper(base, size, true, permissions, flags);
		}

		// Success, so return the base address.
		return reinterpret_cast<void*>(base);

		//
		// If the requested memory range was not available and the memory was required to be based
		// at that location, then fail.
		//
akvmFailed:
		if (!(flags & ALLOCATE_SUGGESTED_BASE))
		{
			throw OutOfMemoryException();
		}
	}

	// Non-based large page allocation.
	if (flags & ALLOCATE_LARGE_PAGES)
	{
		//
		// Loop through PDEs looking for a free range that can hold what we're
		// trying to allocate.
		//
		unsigned sizeRemaining = size;
		for (unsigned i = 769; i < 1024; i++)
		{
			if (mmKernelPageDir[i] & PRESENT)
			{
				// Reset the counter and proceed to the next PDE.
				sizeRemaining = size;
				continue;
			}
			else
			{
				sizeRemaining -= size;
				if (!sizeRemaining)
				{
					//
					// We found our range, so backtrack to the first PDE of the range
					// and start looping.
					//
					for (unsigned n = i - (size - 1) / 0x400000; n <= i; n++)
					{
						processPageDir[i] = mmKernelPageDir[n] = (unsigned)AllocatePhysicalMemory(0x400000);
						processPageDir[i] = mmKernelPageDir[n] |= PRESENT | LARGE | FULL;

						if ((permissions & WRITE))
						{
							processPageDir[i] = mmKernelPageDir[n] |= READ_WRITE;
						}

						if (flags & ALLOCATE_ALLOW_USERMODE)
						{
							processPageDir[i] = mmKernelPageDir[n] |= USERMODE;
						}

						if (flags & ALLOCATE_GLOBAL_CACHE)
						{
							processPageDir[i] = mmKernelPageDir[n] |= GLOBAL;
						}
					}

					// The memory was successfully allocated, so return the base address.
					return reinterpret_cast<void*>(i * 0x400000);
				}
			}
		}
	}
	else
	{
		for (unsigned i = 0xC0400000; i <= (0xFFC00000 - size); )
		{
			unsigned base = PrvSmallVirtualKernelPageHelper(i, size, false, permissions, flags);
			if (!base)
			{
				PrvSmallVirtualKernelPageHelper(i, size, true, permissions, flags);
				return reinterpret_cast<void*>(i);
			}
			i = base;
		}
	}

	//
	// If this point was reached, there was no available range large enough
	// to service this allocation request.
	//
	throw OutOfMemoryException();
}

void* Kernel::AllocateUserVirtualMemory(unsigned size, Flags flags, void* preferredBase, void* physicalBacking, Process* process)
{
	if (!size)
		throw InvalidParameterException();
	flags = flags & (READ_ONLY | LARGE_PAGES | IMMEDIATE_ALLOCATION | COPY_ON_WRITE | SHARED);
	unsigned base = (unsigned)preferredBase;
	unsigned physical = (unsigned)physicalBacking & 0xFFFFF000;
	if (flags & LARGE_PAGES)
	{
		size = Align(size, 0x400000);
		base = base / 0x400000 * 0x400000;
	}
	else
	{
		size = Align(size, 0x1000);
		base = base / 0x1000 * 0x1000;
	}
	if (!process)
		process = GetCurrentProcess();
	unsigned* pageDir = process->pageDirectory;
	process->memoryLock->Wait();
	//TODO: large pages

	base = (unsigned)MiAddMemoryRange(size, flags, (void*)base, (Mapping*)physicalBacking, process);
	if (!base)
	{
		process->memoryLock->Release();
		return 0;
	}

	unsigned* sharedDir = 0;
	Mapping* map = (Mapping*)physicalBacking;
	if (flags & SHARED)
		sharedDir = map->originalProcess->pageDirectory;
	unsigned* pte;
	for (unsigned i=0; i<size; i+=4096)
	{
		if ((pageDir[(base + i)/0x400000] & PRESENT) == 0)			//If pagedir entry is null
		{
			void* pageTable = memalign(0x1000, 0x1000);		//Allocate a new page table
			pageDir[(base + i)/0x400000] = (unsigned)VirtualToPhysical(pageTable);
			pageDir[(base + i)/0x400000] |= PRESENT | USERMODE | READ_WRITE;
			process->pageTables[VirtualToPhysical((void*)pageTable)] = (void*)pageTable;
			pte = (unsigned*)pageTable;
			for (int x=0; x<1024; x++)								//Clear the page table entries
				pte[x] = 0;
		}
		else
		{
			unsigned* physicalPTE = (unsigned*)(pageDir[(base + i)/0x400000] & 0xFFFFF000);
			std::map<void*,void*,MiVoidCompare>::iterator entry = process->pageTables.find(physicalPTE);
			if (entry == process->pageTables.end())
				Panic("Memory tables corrupted");
			pte = (unsigned*)entry->second;
		}

		if (((flags & SHARED) == 0) && ((flags & IMMEDIATE_ALLOCATION) || physical))
		{
			if (physical)
			{
				pte[((base+i)%0x400000)/0x1000] = physical | PRESENT | USERMODE;
				physical += 4096;
			}
			else
				pte[((base+i)%0x400000)/0x1000] = (unsigned)AllocatePhysicalMemory() | PRESENT | USERMODE;
			//Debug("AllocatePhysical: ", pte[((base+i)%0x400000)/0x1000]);
			flags |= ALLOCATED;
		}
		else if (flags & SHARED)
		{
			unsigned* physicalPTE = (unsigned*)(sharedDir[((unsigned)map->base + i)/0x400000] & 0xFFFFF000);
			std::map<void*,void*,MiVoidCompare>::iterator entry = map->originalProcess->pageTables.find(physicalPTE);
			if (entry == map->originalProcess->pageTables.end())
				Panic("Memory tables corrupted (Shared PTE)");
			unsigned* mapPte = (unsigned*)entry->second;
			pte[((base+i)%0x400000)/0x1000] |= (mapPte[(((unsigned)map->base + i)%0x400000)/0x1000] & 0xFFFFF000) | PRESENT | USERMODE;
			flags |= ALLOCATED;
		}
		else
			pte[((base+i)%0x400000)/0x1000] = USERMODE;
		if ((flags & READ_ONLY) == 0)
			pte[((base+i)%0x400000)/0x1000] |= READ_WRITE;
	}

	if (GetCurrentProcess() == process)
	{
		__asm__ __volatile__ ("mov %%cr3,%%eax; mov %%eax,%%cr3": : :"eax");
		if ((flags & SHARED) == 0)
		{
			for (unsigned* zero = (unsigned*)base; (unsigned)zero < base + size; zero++)
				*zero = 0;
		}
	}
	//TODO: Zero memory if current process != process

	process->memoryInUse += size;
	process->memoryLock->Release();
	return (void*)base;
}

int Kernel::FreeVirtualMemoryByHandle(void* address, unsigned size, unsigned processId)
{
	Process* p = 0;
	if (!(processId && (p = (Process*)GetObjectFromHandle(processId)) && p->type == PROCESS))
		p = 0;
	if ((unsigned)address >= 0xC0000000)
		CrashProcess(GetCurrentProcess(), "Illegal system memory access", (unsigned)address);
	return FreeVirtualMemory(address, size, p);
}

void Kernel::Private::InvalidateTLBPage(void* virtualAddress)
{
	//__asm__ __volatile__ ("invlpg (%%eax)" : : "a" (virtualAddress));
	__asm__ __volatile__ ("mov %%cr3, %%eax; mov %%eax, %%cr3": : :"eax");
}

void Kernel::Private::InvalidateUserTLB()
{
	__asm__ __volatile__ ("mov %%cr3,%%eax; mov %%eax,%%cr3": : :"eax");
}

void* Kernel::MapPhysicalMemory(void* physicalAddress)
{
	DisabledInterruptsRegion dir;
	for (int i = 0; i < 1024; i++)
	{
		if (!(mmPhysicalToVirtualPT[i] & PRESENT))
		{
			mmPhysicalToVirtualPT[i] = reinterpret_cast<unsigned>(physicalAddress);
			mmPhysicalToVirtualPT[i] |= PRESENT | READ_WRITE | GLOBAL;
			void* address = reinterpret_cast<void*>(0xFFC00000 + i * 0x1000);
			InvalidateTLBPage(address);
			return address;
		}
	}

	throw OutOfMemoryException();
}

void Kernel::UnmapPhysicalMemory(void* virtualAddress)
{
	DisabledInterruptsRegion dir;
	unsigned address = reinterpret_cast<unsigned>(virtualAddress);
	if (address < 0xFFC00000)
	{
		throw InvalidParameterException();
	}

	mmPhysicalToVirtualPT[(address - 0xFFC00000) / 0x1000] = 0;
	InvalidateTLBPage(virtualAddress);
}

void* Kernel::VirtualToPhysical(void* address)
{
	unsigned adr = (unsigned)address;
	if (adr >= 0xC0000000)
	{
		unsigned* pd = (unsigned*)0xC0110000;
		return (void*)((pd[adr/0x400000] & 0xFFFFF000) + adr % 0x400000);
	}
	return 0;
}

MemoryRange::MemoryRange(Flags flags, unsigned start, unsigned end, Mapping* map)
{
	this->flags = flags;
	this->start = start;
	this->end = end;
	this->map = map;
}
