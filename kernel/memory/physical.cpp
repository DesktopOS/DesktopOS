/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Physical memory routines
*   Desktop Kernel Core Component
**********************************************************/
#include <exceptions.h>
#include <kernel.h>
#include <memory.h>
#include <runtime.h>
using namespace Kernel;

size_t Memory::m_freePhysical = 0;
Lock::Token Memory::m_kernelVirtualLock;
void* Memory::m_lowPhysicalAddress = nullptr;
Lock::Token Memory::m_physicalLock;
unsigned Memory::m_physicalPage[32768] = {};
size_t Memory::m_totalPhysical = 0;


///
/// \brief Get free physical memory.
///
/// \return Free physical memory, in bytes.
///
size_t Memory::GetFree()
{
    return m_freePhysical;
}

///
/// \brief Get total physical memory.
///
/// \return Total physical memory, in bytes.
///
size_t Memory::GetTotal()
{
    return m_totalPhysical;
}

///
/// \brief Initialize physical memory structures.
///
void Memory::InitializePhysical()
{
    // First 4 megabytes of memory are used/reserved.
    for (int i = 0; i < 32; i++)
    {
        m_physicalPage[i] = 0xFFFFFFFF;
    }

    m_freePhysical = m_totalPhysical - (4096 * 1024);
}

///
/// \brief Allocate physical memory.
///
/// The memory returned by this function is page-aligned, unless the LowAddress
/// flag is passed in.
///
/// \param size     : Amount of memory to allocate.
/// \param flags    : Optionally specify that the memory comes from low address
///                   space.
///
/// \throw InvalidParameterException    : A zero byte allocation was requested.
/// \throw OutOfMemoryException         : There is insufficient memory.
///
/// \return Base address of the allocated memory.
///
void* Memory::AllocatePhysical(size_t size, int flags)
{
    Lock lock(m_physicalLock);

    if (flags & PhysicalFlags::LowAddress)
    {
        void* address = m_lowPhysicalAddress;
        m_lowPhysicalAddress = reinterpret_cast<void*>(reinterpret_cast<char*>(m_lowPhysicalAddress) + size);
        return address;
    }

    size = AlignToBoundaryUp(size);
    if (!size)
    {
        throw InvalidParameterException();
    }

    //
    // Easy check that lets us avoid checking the memory bitmap if we know there is
    // not enough free memory.
    //
    if (m_freePhysical < size)
    {
        throw OutOfMemoryException();
    }

    //
    // For sizes larger than 128 KB, we want to skip the appropriate number of
    // sections to maintain alignment, up to a 4 MB alignment limit.
    //
    size_t skip = (size - 1) / 0x20000;

    //
    // Determine the number of sections that each array location will need to be
    // split into for searching.
    //
    size_t sections = size % 0x20000;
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
    for (size_t i = 32; i < (m_totalPhysical / 0x20000); i += skip + 1)
    {
        // Skip fully allocated 128 KB blocks.
        if (m_physicalPage[i] == 0xFFFFFFFF)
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
            for (size_t n = 0; n < sections; n += 32 / sections)
            {
                if ((m_physicalPage[i] & mask) == 0)
                {
                    m_physicalPage[i] |= mask;
                    m_freePhysical -= size;
                    return reinterpret_cast<void*>(i * 0x20000 + n * 0x1000);
                }

                mask <<= 32 / sections;
            }
        }
        else
        {
            // Search ahead the correct number of blocks to see if all are free.
            for (size_t n = i; n < (i + size / 0x20000); n++)
            {
                //
                // We've extended beyond the amount of physical memory in the
                // system, so abort.
                //
                if (n >= (m_totalPhysical / 0x20000))
                {
                    throw OutOfMemoryException();
                }

                // One of the blocks is taken, so try the main loop again.
                if (m_physicalPage[n] != 0)
                {
                    goto tryAgain;
                }
            }

            // Mark the blocks as taken, and return the memory address.
            for (size_t n = i; n < (i + size / 0x20000); n++)
            {
                m_physicalPage[n] = 0xFFFFFFFF;
            }

            m_freePhysical -= size;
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