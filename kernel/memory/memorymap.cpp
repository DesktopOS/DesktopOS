/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* Memory map support
* Desktop Core Component
****************************************/

#include <list>
#include <memory.h>
#include <process.h>
using namespace Kernel;
using namespace std;


MemoryRange* Kernel::MiFindMemoryRange(void* address, Process* process)
{
	if (!process)
		process = ProcessManager::CurrentProcess;

	unsigned addr = 0;//(unsigned)address;
	MemoryRange* mem;
	list<MemoryRange*>::iterator memitr;
	/*for (memitr = process->memoryMap.begin(); memitr != process->memoryMap.end(); ++memitr)
	{
		mem = *memitr;
		if (mem->start <= addr && mem->end > addr)
			return mem;

		if (mem->start > addr)
			return 0;
	}*/

	return 0;
}

bool Kernel::MiRemoveMemoryRange(unsigned size, void* address, Process* process)
{
	if (!process)
		process = ProcessManager::CurrentProcess;

	unsigned addr = 0;//(unsigned)address;
	MemoryRange* mem;
	list<MemoryRange*>::iterator memitr;
	/*for (memitr = process->memoryMap.begin(); memitr != process->memoryMap.end(); ++memitr)
	{
		mem = *memitr;

		// Address starts in this range, but not directly at the beginning
		if (mem->start < addr && mem->end > addr)
		{
			// Fits entirely within the range, but doesn't reach the end
			if (mem->end > (addr + size))
			{
				unsigned start = mem->start;
				mem->start = addr + size;
				process->memoryMap.insert(memitr, new MemoryRange(mem->flags, start, addr, mem->map));
				return true;
			}

			// Fits entirely within the range, and exactly meets the end
			if (mem->end == (addr + size))
			{
				mem->end = addr;
				return true;
			}

			// The address region spans outside of the current range
			unsigned end = mem->end;
			mem->end = addr;
			size -= (end - addr);
			addr = end;
		}

		// Address starts directly at beginning of range
		else if (mem->start == addr)
		{
			// Fits entirely within the range, but doesn't reach the end
			if (mem->end > (addr + size))
			{
				mem->start = addr + size;
				return true;
			}

			// Fits entirely within the range, and exactly meets the end
			if (mem->end == (addr + size))
			{
				process->memoryMap.erase(memitr);
				return true;
			}

			// The address region spans outside of the current range
			size -= (mem->end - addr);
			addr = mem->end;
			memitr = process->memoryMap.erase(memitr);
			--memitr;
		}

		// Address starts before beginning of range
		else
		{
			// Memory region ends before this range starts
			if ((addr + size) <= mem->start)
				return true;

			// Memory region ends before the end of this memory range
			if ((addr + size) < mem->end)
			{
				mem->start = addr + size;
				return true;
			}

			// Memory region ends directly at the end of the memory range
			if ((addr + size) == mem->end)
			{
				process->memoryMap.erase(memitr);
				return true;
			}

			// Memory region runs beyond the end of the range
			{
				size -= (mem->end - addr);
				addr = mem->end;
				memitr = process->memoryMap.erase(memitr);
				--memitr;
			}
		}
	}*/

	return true;
}
