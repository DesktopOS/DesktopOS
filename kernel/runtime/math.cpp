/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* Math library
* Desktop Core Component
****************************************/

#include <runtime.h>
using namespace Kernel;

unsigned Kernel::Power(unsigned base, unsigned exp)
{
	unsigned ret = 1;
	for (unsigned i=0; i<exp; i++)
		ret *= base;
	return ret;
}

unsigned Kernel::Align(unsigned number, unsigned bound)
{
	if (number % bound)
		return number + (bound - (number % bound));
	else
		return number;
}

unsigned Kernel::AlignToBoundaryDown(unsigned number, unsigned low, unsigned high)
{
	if (number < low)
	{
		return 0;
	}

	//
	// If the number is at or beyond the high boundary, round the number down to
	// the correct alignment.
	//
	if (number >= high)
	{
		return number / high * high;
	}

	//
	// Step through each power of two from the high boundary / 2 to the low
	// boundary. If we find a number greater than or equal to that boundary, then
	// return the boundary, effectively rounding down to the nearest power of two.
	//
	for (unsigned bound = high >> 1; bound >= low; bound >>= 1)
	{
		if (number >= bound)
		{
			return bound;
		}
	}

	// This point is never reached.
	return 0;
}

unsigned Kernel::AlignToBoundaryUp(unsigned number, unsigned low, unsigned high)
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
