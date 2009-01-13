/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* Virtual memory routines
* Desktop Core Component
****************************************/

#include <debug.h>
#include <malloc.h>
#include <map>
#include <memory.h>
#include <process.h>
#include <runtime.h>
using namespace Kernel;
using namespace std;

extern bool psHasFirstTaskRun;
unsigned* mmKernelPageDir = (unsigned*)0xC0110000;

#define PRESENT			1
#define READ_WRITE		2
#define WRITE_VIOLATION	2
#define USERMODE		4
#define LARGE			128
#define GLOBAL			256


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
	unsigned* ptr = (unsigned*)0xC0110000;
	for (int i=0; i<768; i++)
		ptr[i] = 0;
	for (int i=769; i<1024; i++)
		ptr[i] = 0;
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

void* Kernel::AllocateVirtualKernelMemory(unsigned size, Flags flags, void* preferredBase, void* physicalBacking)
{
	if (!size)
	{
		DbgPrintf("MmAllocateVirtualKernelMemory size==0");
		return 0;
	}

	unsigned base = (unsigned)preferredBase;
	unsigned physical = (unsigned)physicalBacking & 0xFFC00000;
	if (flags & SMALL_PAGES)
	{
		size = Align(size, 0x1000);
		base = base / 0x1000 * 0x1000;
	}
	else
	{
		size = Align(size, 0x400000);
		base = base / 0x400000 * 0x400000;
	}

	if (base < 0xC0000000)
		base = 0xC0000000;
	unsigned* processPageDir = mmKernelPageDir;
	if (GetCurrentProcess() && !GetCurrentProcess()->IsSystem())
		processPageDir = GetCurrentProcess()->pageDirectory;

	if ((flags & SMALL_PAGES) == 0)
	{
		for (unsigned i=base/0x400000; i<1024; i++)
		{
			if ((mmKernelPageDir[i] & PRESENT) == 0)
			{
				unsigned start = i;
				for (; i < start + size / 0x400000; i++)
				{
					if (mmKernelPageDir[i] & PRESENT)
						break;
				}
				if (i != start)
				{
					for (i = start; i < start + size / 0x400000; i++)
					{
						if (physical)
						{
							processPageDir[i] = mmKernelPageDir[i] = physical;
							physical += 0x400000;
						}
						else
							processPageDir[i] = mmKernelPageDir[i] = (unsigned)AllocatePhysicalMemory(0x400000);
						processPageDir[i] = mmKernelPageDir[i] |= PRESENT | LARGE | GLOBAL;

						if ((flags & READ_ONLY) == 0)
							processPageDir[i] = mmKernelPageDir[i] |= READ_WRITE;
						if (flags & ALLOW_USERMODE)
							processPageDir[i] = mmKernelPageDir[i] |= USERMODE;
					}
					return (void*)(start * 0x400000);
				}
			}
		}
	}
	//TODO: small pages
	DbgPrintf("MmAllocateVirtualKernelMemory unable to find page");
	return 0;
}

void* Kernel::AllocateVirtualUserMemory(unsigned size, Flags flags, void* preferredBase, void* physicalBacking, Process* process)
{
	if (!size)
		return 0;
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
				CrashProcess(process, "Memory tables corrupted");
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
				CrashProcess(process, "Memory tables corrupted (Shared PTE)");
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

void* Kernel::AllocateVirtualMemory(unsigned size, Flags flags, void* preferredBase, void* physicalBacking, unsigned processId)
{
	Process* p = 0;
	if (!(processId && (p = (Process*)GetObjectFromHandle(processId)) && p->type == PROCESS))
		p = 0;
	return AllocateVirtualUserMemory(size, flags, preferredBase, physicalBacking, p);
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

/*void* operator new(size_t size)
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
}*/

MemoryRange::MemoryRange(Flags flags, unsigned start, unsigned end, Mapping* map)
{
	this->flags = flags;
	this->start = start;
	this->end = end;
	this->map = map;
}
