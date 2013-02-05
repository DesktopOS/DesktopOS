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
/// \brief Mark a region of physical memory as reserved.
///
/// \param physicalAddress  : Base address to reserve.
/// \param size             : Amount of memory to reserve, in bytes.
///
void Memory::ReservePhysical(void* physicalAddress, size_t size, unsigned align)
{
    size_t start = AlignToBoundaryDown(reinterpret_cast<size_t>(physicalAddress));
    size = AlignToBoundaryUp((reinterpret_cast<size_t>(physicalAddress) % start) + size);

    if (start > m_totalPhysical)
    {
        return;
    }

    for (size_t i = start / 0x20000; i <= (size + start) / 0x20000; i++)
    {
        unsigned mask = 0xffffffff;

        if (i == (start / 0x20000))
        {
            mask <<= (start % 0x20000) / 0x1000;
        }

        if (i == ((size + start) / 0x20000))
        {
            int shift = (0x20000 - ((size + start) % 0x20000)) / 0x1000;
            if (shift == (sizeof(size_t) * 8))
            {
                mask = 0;
            }
            else
            {
                mask >>= shift;
            }
        }
        
        DbgPrintf("Addr %x, size %x, i %u, mask %x", start, size, i, mask);
        mask &= ~m_physicalPage[i];
        m_physicalPage[i] |= mask;

        for (int n = 0; n < 31; n++)
        {
            if (((i * 0x20000 + n * 0x1000) < m_totalPhysical) && (mask & 1))
            {
                m_freePhysical -= 0x1000;
            }

            mask >>= 1;
        }
    }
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
/// \param align    : Memory address alignment.
///
/// \throw InvalidParameterException    : A zero byte allocation was requested,
///                                       or invalid alignment was specified.
/// \throw OutOfMemoryException         : There is insufficient memory.
///
/// \return Base address of the allocated memory.
///
void* Memory::AllocatePhysical(size_t size, int flags, unsigned align)
{
    if (!size || (align % 0x1000))
    {
        throw InvalidParameterException();
    }

    size = AlignToBoundaryUp(size, align);
    //Lock lock(m_physicalLock);
    DisabledInterruptsRegion dir;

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

    size_t i = (flags & PhysicalFlags::LowAddress) ? 0 : 32;
    size_t upper_bound = (flags & PhysicalFlags::LowAddress) ? 32 : (m_totalPhysical / 0x20000);
    for (; i < upper_bound; i += skip + 1)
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