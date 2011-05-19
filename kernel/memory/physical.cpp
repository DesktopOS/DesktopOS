/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* Physical memory allocation/deallocation
* Desktop Core Component
****************************************/

#include <debug.h>
#include <exceptions.h>
#include <kernel.h>
#include <memory.h>
#include <runtime.h>
using namespace Kernel;

unsigned mmPhysicalPage[32768];
unsigned mmFreePhysicalMemory;
unsigned mmPhysicalMemory;
void* mmLowMemoryLocation;


void* Kernel::AllocateLowMemory(int size)
{
	void* ret = mmLowMemoryLocation;
	mmLowMemoryLocation = (void*)((unsigned)mmLowMemoryLocation + size);
	return ret;
}

/**
 * Initializes the free physical page lists. Gets amount of physical memory
 * from mmPhysicalMemory.
 */
void Kernel::MiInitializeFreePages()
{
	DbgPrintf("Initializing free page list");
	for (int i=0; i<32; i++)			// First 4 megabytes of memory are used/reserved
		mmPhysicalPage[i] = 0xFFFFFFFF;
	for (int i=32; i<32768; i++)		// Remaining memory is free
		mmPhysicalPage[i] = 0;
	mmLowMemoryLocation = (void*)0xc0000600;
	mmFreePhysicalMemory = (mmPhysicalMemory - 4) * 0x100000;
}

///
/// \brief Allocate a chunk of physical memory, properly aligned.
/// \param size - amount of memory to allocate.
/// \return base address of the allocated memory.
/// \throw OutOfMemoryException if there are no properly aligned blocks of
///		   sufficient length to fulfill the request.
///
void* Kernel::AllocatePhysicalMemory(unsigned size)
{
	DbgPrintf("AllocatePhysicalMemory called; size=0x%x, mmFreePhysicalMemory=0x%x", size, mmFreePhysicalMemory);
	size = AlignToBoundaryUp(size);
	if (!size)
	{
		throw InvalidParameterException();
	}

	//
	// Disable interrupts throughout, so that there is no chance of the same
	// address being given out twice.
	//
	DisabledInterruptsRegion dir;

	//
	// Easy check that lets us avoid checking the memory bitmap if we know there is
	// not enough free memory.
	//
	if (mmFreePhysicalMemory < size)
	{
		throw OutOfMemoryException();
	}

	//
	// For sizes larger than 128 KB, we want to skip the appropriate number of
	// sections to maintain alignment, up to a 4 MB alignment limit.
	//
	unsigned skip = (size - 1) / 0x20000;

	//
	// Determine the number of sections that each array location will need to be
	// split into for searching.
	//
	unsigned sections = size % 0x20000;
	if (sections == 0)
	{
		sections = 0x20000;
	}
	sections = 0x20000 / sections;

	//
	// Skip the first 4 MB, because they are always reserved. Only search into the
	// upper bound of physical memory. Skip the appropriate number of pages
	// in-between for alignment.
	//
	for (unsigned i = 32; i < (mmPhysicalMemory * 0x100000 / 0x20000); i += skip + 1)
	{
		// Skip fully allocated 128 KB blocks.
		if (mmPhysicalPage[i] == 0xFFFFFFFF)
		{
			continue;
		}

		// If sections > 1, we are searching within subsets of the array location.
		if (sections > 1)
		{
			//
			// Create an initial mask to check, which covers 1/sections portion of
			// the array location.
			//
			unsigned mask = 1;
			switch (sections)
			{
			case 16:
				mask = 3;
				break;
			case 8:
				mask = 0xF;
				break;
			case 4:
				mask = 0xFF;
				break;
			case 2:
				mask = 0xFFFF;
				break;
			}

			//
			// Search through the subsections and apply the current mask. If the memory
			// is free, then allocate it. Otherwise, shift the mask and continue looking.
			//
			for (unsigned n = 0; n < sections; n += 32 / sections)
			{
				if ((mmPhysicalPage[i] & mask) == 0)
				{
					mmPhysicalPage[i] |= mask;
					mmFreePhysicalMemory -= size;
					return reinterpret_cast<void*>(i * 0x20000 + n * 0x1000);
				}

				mask <<= 32 / sections;
			}
		}
		else
		{
			// Search ahead the correct number of blocks to see if all are free.
			for (unsigned n = i; n < (i + size / 0x20000); n++)
			{
				//
				// We've extended beyond the amount of physical memory in the
				// system, so abort.
				//
				if (n >= (mmPhysicalMemory * 0x100000 / 0x20000))
				{
					throw OutOfMemoryException();
				}

				// One of the blocks is taken, so try the main loop again.
				if (mmPhysicalPage[n] != 0)
				{
					goto tryAgain;
				}
			}

			// Mark the blocks as taken, and return the memory address.
			for (unsigned n = i; n < (i + size / 0x20000); n++)
			{
				mmPhysicalPage[n] = 0xFFFFFFFF;
			}

			mmFreePhysicalMemory -= size;
			DbgPrintf("Returning physical memory of size 0x%x at base 0x%x", size, i * 0x20000);
			return reinterpret_cast<void*>(i * 0x20000);
		}
tryAgain:;
	}

	//
	// The loop is complete, and there were no blocks large enough to satisfy the
	// request.
	//
	throw OutOfMemoryException();
}

///
/// \brief Free a block of physical memory.
/// \param address - start address of the memory to be freed.
/// \param size - amount of memory to free.
///
void Kernel::FreePhysicalMemory(void* address, unsigned size)
{
	DbgPrintf("Freeing physical memory of size 0x%x at address 0x%x", size, address);

	// Get the memory addresses aligned to the proper boundaries.
	unsigned addr = AlignToBoundaryUp(reinterpret_cast<unsigned>(address), 0x1000, 0x1000);
	size = AlignToBoundaryDown(size - (reinterpret_cast<unsigned>(address) - addr),
				0x1000,
				0x1000);
	if (size == 0)
	{
		return;
	}

	// Prepare for searching the physical memory bitmap, with interrupts disabled.
	unsigned start = addr;
	bool upperBoundBelowLimit = false;
	DisabledInterruptsRegion dir;

	// Make sure each 128 KB element that needs to be included is checked.
	for (unsigned i = addr / 0x20000; i <= (addr + size) / 0x20000; i++)
	{
		//
		// Set the boolean to true if we will not be reaching the end of this
		// particular element.
		//
		if (((start % 0x20000) + size) < 0x20000)
		{
			upperBoundBelowLimit = true;
		}

		//
		// If the start is beyond the beginning of the element, and the end is
		// before the end of the element, then take each of the bits, and clear
		// them from the element.
		//
		if ((start % 0x20000) && upperBoundBelowLimit)
		{
			for (unsigned n = (start % 0x20000) / 0x1000; n <= ((start + size) % 0x20000) / 0x1000; n++)
			{
				mmPhysicalPage[i] &= ~(1 << n);
			}
		}
		// If start is beyond beginning, but end actually reaches the end...
		else if (start % 0x20000)
		{
			mmPhysicalPage[i] &= (1 << (start % 0x20000)) - 1;
		}
		// The opposite case.
		else if (upperBoundBelowLimit)
		{
			mmPhysicalPage[i] &= 0xFFFFFFFF << ((addr + size) % 0x20000);
		}
		// Finally, an easy one: an element that we want to totally clear.
		else
		{
			mmPhysicalPage[i] = 0;
		}

		// Increase start, making sure it goes to the next 0x20000 boundary.
		start += 0x20000 - (start % 0x20000);
	}

	mmFreePhysicalMemory += size;
}
