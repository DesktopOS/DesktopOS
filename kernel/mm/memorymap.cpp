/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Memory map support
* Desktop Core Component
****************************************/

#include <kernel.h>
#include <list>
using namespace Kernel;

// Caller MUST be holding the process' memory lock!
void* MiAddMemoryRange(unsigned size, Flags flags, void* preferredBase, Mapping* sharedMapping, Process* process)
{
	if (!size)
		return 0;
	flags = flags & (READ_ONLY | LARGE_PAGES | IMMEDIATE_ALLOCATION | COPY_ON_WRITE | SHARED);
	unsigned base = (unsigned)preferredBase;
	MemoryRange* mem;
	if (flags & LARGE_PAGES)
	{
		size = RtlAlign(size, 0x400000);
		base = base / 0x400000 * 0x400000;
	}
	else
	{
		size = RtlAlign(size, 0x1000);
		base = base / 0x1000 * 0x1000;
	}
	if (!process)
		process = Ps::GetCurrentProcess();
	
	list<MemoryRange*>::iterator memitr;
	if (process->memoryMap.empty())
	{
		if (!base && (flags & LARGE_PAGES))
			base = 0x400000;
		else if (!base)
			base = 0x1000;
		
		process->memoryMap.push_back(new MemoryRange(flags, base, base + size, sharedMapping));
		return (void*)base;
	}
	
	MemoryRange* last = new MemoryRange(INVALID, 0, 0x1000);
	if (base)
	{
		for (memitr = process->memoryMap.begin(); memitr != process->memoryMap.end(); ++memitr)
		{
			mem = *memitr;
			if (last->end <= base && mem->start >= (last->end + size))
			{
				// Merge previous memory range with new one if necessary
				if (last->end == base && last->flags == flags && last->map == sharedMapping)
				{
					last->end = base + size;
					
					// Also merge with next memory range if necessary
					if (mem->start == (base + size) && mem->flags == flags && mem->map == sharedMapping)
					{
						last->end = mem->end;
						process->memoryMap.erase(memitr);
					}
					
					return (void*)base;
				}
				
				// If this range needs to be merged with the next...
				else if (mem->start == (base + size) && mem->flags == flags && mem->map == sharedMapping)
				{
					mem->start = base;
					return (void*)base;
				}
				
				// No merging required, so make a new range
				process->memoryMap.insert(new MemoryRange(flags, base, base + size, sharedMapping));
				return (void*)base;
			}
			else if (last->end > base)
				return 0;
			last->end = mem->end;
		}
		
		if (last->end <= base && (base + size) <= 0xC0000000)
			found = true;
	}
	else
	{
		for (memitr = process->memoryMap.begin(); memitr != process->memoryMap.end(); ++memitr)
		{
			mem = *memitr;
			if ((mem->start - last->end) >= size)
			{
				found = true;
				base = last->end;
				break;
			}
			last->end = mem->end;
		}
		
		if ((last->end + size) <= 0xC0000000)
		{
			base = last->end;
			found = true;
		}
	}
	
	return 0;
}
