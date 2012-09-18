/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Math support routines
*   Desktop Kernel Core Component
**********************************************************/
#include <runtime.h>
using namespace Kernel;


///
/// \brief Round number down to boundary.
///
/// \param number   : Number to round.
/// \param boundary : Boundary to round down to.
///
/// \return Rounded number.
///
size_t Kernel::AlignToBoundaryDown(size_t number, size_t boundary)
{
    return number / boundary * boundary;
}

///
/// \brief Round number up to boundary.
///
/// \param number   : Number to round.
/// \param low      : Minimal boundary to round up to.
/// \param high     : Highest boundary to return.
///
/// \return Rounded number.
///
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

///
/// \brief Convert a binary-coded decimal to an integer.
///
/// \param bcd  : Binary-coded decimal to convert.
///
/// \return Integer representation of bcd.
///
unsigned Kernel::BcdToInteger(unsigned bcd)
{
    unsigned ret = 0;
    ret += (bcd & 0xF);
    ret += (((bcd & 0xF0) >> 4) * 10);
    ret += (((bcd & 0xF0) >> 8) * 100);
    ret += (((bcd & 0xF0) >> 12) * 1000);
    ret += (((bcd & 0xF0) >> 16) * 10000);
    ret += (((bcd & 0xF0) >> 20) * 100000);
    ret += (((bcd & 0xF0) >> 24) * 1000000);
    ret += (((bcd & 0xF0) >> 28) * 10000000);
    return ret;
}