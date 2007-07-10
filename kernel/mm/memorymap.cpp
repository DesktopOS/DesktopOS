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
using namespace std;

// Caller MUST be holding the process' memory lock!
void* Kernel::MiAddMemoryRange(unsigned size, Flags flags, void* preferredBase, Mapping* sharedMapping, Process* process)
{
	if (!size)
		return 0;
	flags = flags & (READ_ONLY | LARGE_PAGES | IMMEDIATE_ALLOCATION | COPY_ON_WRITE | SHARED);
	unsigned base = (unsigned)preferredBase;
	MemoryRange* mem;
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
				process->memoryMap.insert(memitr, new MemoryRange(flags, base, base + size, sharedMapping));
				return (void*)base;
			}
			else if (last->end > base)
				return 0;
			last->end = mem->end;
		}
		
		if (last->end <= base && (base + size) <= 0xC0000000)
		{
			// Merge with previous range if they match
			if (last->end == base && last->flags == flags && last->map == sharedMapping)
			{
				last->end = base + size;
				return (void*)base;
			}
			
			process->memoryMap.push_back(new MemoryRange(flags, base, base+size, sharedMapping));
			return (void*)base;
		}
	}
	else
	{
		for (memitr = process->memoryMap.begin(); memitr != process->memoryMap.end(); ++memitr)
		{
			mem = *memitr;
			if ((mem->start - last->end) >= size)
			{
				base = last->end;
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
				process->memoryMap.insert(memitr, new MemoryRange(flags, base, base + size, sharedMapping));
				return (void*)base;
			}
			last->end = mem->end;
		}
		
		if ((last->end + size) <= 0xC0000000)
		{
			base = last->end;
			if (last->end == base && last->flags == flags && last->map == sharedMapping)
			{
				last->end = base + size;
				return (void*)base;
			}
			
			process->memoryMap.push_back(new MemoryRange(flags, base, base+size, sharedMapping));
			return (void*)base;
		}
	}
	
	return 0;
}

MemoryRange* Kernel::MiFindMemoryRange(void* address, Process* process)
{
	if (!process)
		process = Ps::GetCurrentProcess();
	
	unsigned addr = (unsigned)address;	
	MemoryRange* mem;
	list<MemoryRange*>::iterator memitr;
	for (memitr = process->memoryMap.begin(); memitr != process->memoryMap.end(); ++memitr)
	{
		mem = *memitr;
		if (mem->start <= addr && mem->end > addr)
			return mem;
		
		if (mem->start > addr)
			return 0;
	}
	
	return 0;	
}

bool Kernel::MiRemoveMemoryRange(unsigned size, void* address, Process* process)
{
	if (!process)
		process = Ps::GetCurrentProcess();
	
	unsigned addr = (unsigned)address;	
	MemoryRange* mem;
	list<MemoryRange*>::iterator memitr;
	for (memitr = process->memoryMap.begin(); memitr != process->memoryMap.end(); ++memitr)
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
	}
	
	return true;	
}
