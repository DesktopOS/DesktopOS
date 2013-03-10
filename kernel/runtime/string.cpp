/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   String routines
*   Desktop Kernel Core Component
**********************************************************/
#include <runtime.h>
#include <string.h>
using namespace Kernel;


///
/// \brief Concatenate a source string to a destination string.
///
/// This function is guaranteed to null-terminate the destination string.
///
/// \param dest : Destination string.
/// \param size : Size, in bytes, of destination string buffer.
/// \param src  : Source string to concatenate.
///
/// \return true if the entire source string was concatenated.
///
bool Kernel::ConcatenateString(char* dest, size_t size, const char* src)
{
    if (!size)
    {
        return false;
    }

    size_t i = 0, n = 0;
    while (dest[i++]);
    i--;

    do
    {
        if (size <= i + 1)
        {
            dest[i] = 0;
            if (src[n])
            {
                return false;
            }
            else
            {
                return true;
            }
        }

        dest[i++] = src[n];
    } while (src[n++]);

    return true;
}

///
/// \brief Copy source string into destination buffer.
///
/// This function is guaranteed to null-terminate the destination string.
///
/// \param dest : Destination buffer.
/// \param size : Size, in bytes, of destination buffer.
/// \param src  : Source string to copy.
///
/// \return true if the entire source string was copied.
///
bool Kernel::CopyString(char* dest, size_t size, const char* src)
{
    if (!size)
    {
        return false;
    }

    size_t i = 0;
    do
    {
        if (size <= i + 1)
        {
            dest[i] = 0;
            if (src[i])
            {
                return false;
            }
            else
            {
                return true;
            }
        }

        dest[i] = src[i];
    } while (src[i++]);

    return true;
}