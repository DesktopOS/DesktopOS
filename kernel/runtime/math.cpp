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
size_t Kernel::AlignToBoundaryDown(size_t number, unsigned boundary)
{
    return number / boundary * boundary;
}

///
/// \brief Round number up to boundary.
///
/// \param number   : Number to round.
/// \param low      : Boundary to round up to.
///
/// \return Rounded number.
///
size_t Kernel::AlignToBoundaryUp(size_t number, unsigned boundary)
{
    if (number % boundary)
    {
        return (number + boundary) / boundary * boundary;
    }
    else
    {
        return number;
    }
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

bool Kernel::IsPowerOf2(unsigned number)
{
    return number && !(number & (number - 1));
}
