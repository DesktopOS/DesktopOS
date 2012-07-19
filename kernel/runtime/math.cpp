/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* Math library
* Desktop Core Component
****************************************/

#include <runtime.h>
using namespace Kernel;

size_t Kernel::AlignToBoundaryUp(size_t number, size_t low, size_t high)
{
	if (number == 0)
	{
		return 0;
	}

	// At least round up to the lowest boundary.
	if (number <= low)
	{
		return low;
	}

	//
	// If the number is at or beyond the high boundary, return the number if it is
	// already aligned. If it is not, round it up to the next alignment.
	//
	if (number >= high)
	{
		if ((number % high) == 0)
		{
			return number;
		}

		return (number + high) - (number % high);
	}

	//
	// Step through each power of two from the low boundary * 2 to the high
	// boundary. If we find a number less than or equal to that boundary, then
	// return the boundary, effectively rounding up to the nearest power of two.
	//
	for (unsigned bound = (low << 1); bound <= high; bound <<= 1)
	{
		if (number <= bound)
		{
			return bound;
		}
	}

	// This point is never reached.
	return 0;
}
