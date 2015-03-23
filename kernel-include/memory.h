/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Memory manager
*   Desktop Kernel Core Component
**********************************************************/
#pragma once
#include <kernel.h>

namespace Kernel
{
    class Process;

    class Memory
    {
        friend class ArchSpecific;
        friend class Boot;

    public:
        enum Permissions
        {
            Read = 1,
            Write = 2,
            Execute = 4
        };

        enum KernelVirtualFlags
        {
            AllowUserMode = 1,
            LargePages = 2,
            GlobalCache = 4,
            SmallPages = 8,
            SuggestedBase = 0x10
        };

        enum PhysicalFlags
        {
            LowAddress = 1
        };

        ///
        /// \brief Allocate memory in the kernel-mode address space.
        ///
        /// More bytes may be allocated than requested.
        ///
        /// \param size         : Number of bytes to allocate.
        /// \param permissions  : Permissions for memory range.
        /// \param flags        : Allocation flags.
        /// \param base         : Preferred base address for memory allocation.
        ///
        /// \throw InvalidParameterException    : Size is 0, or preferred base address
        ///                                       is in user-mode
        /// \throw OutOfMemoryException         : Allocation could not be fulfilled.
        ///
        /// \return Pointer to allocated memory.
        ///
        static void* AllocateKernelVirtual(size_t size,
                                           int permissions,
                                           int flags = 0,
                                           void* base = nullptr);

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
        static void* AllocatePhysical(size_t size, int flags = 0, unsigned align = 0x1000);

        ///
        /// \brief Get base address of kernel-mode address space.
        ///
        /// \return Kernel-mode base address.
        ///
        static void* GetBaseKernelAddressSpace();

        ///
        /// \brief Get free physical memory.
        ///
        /// \return Free physical memory, in bytes.
        ///
        static size_t GetFree();

        ///
        /// \brief Get total physical memory.
        ///
        /// \return Total physical memory, in bytes.
        ///
        static size_t GetTotal();

        ///
        /// \brief Map a physical page into memory.
        ///
        /// \param physicalAddress  : Physical address to map.
        /// \param size             : Size of memory to map, in bytes.
        ///
        /// \throw OutOfMemoryException : There are no pages left for mapping.
        ///
        /// \return Virtual address of mapped page.
        ///
        static void* MapPhysical(void* physicalAddress, size_t size = 0x1000);

        ///
        /// \brief Page fault handler.
        ///
        /// \param error    : Action that caused the fault.
        /// \param address  : Faulting address.
        ///
        static void PageFault(unsigned error, void* address);

        ///
        /// \brief Unmap a previously mapped physical page.
        ///
        /// \param address  : Virtual address returned by MapPhysical.
        /// \param size     : Size of memory to unmap, in bytes.
        ///
        /// \throw InvalidParameterException    : Specified address was not returned by
        ///                                       MapPhysical.
        ///
        static void UnmapPhysical(void* address, size_t size = 0x1000);

        ///
        /// \brief Retrieve the physical address of a virtual page.
        ///
        /// \param address  : Virtual address of page.
        ///
        /// \throw NotImplementedException  : Specified address is not kernel-mode or
        ///                                   is not a large page.
        ///
        /// \return Physical address of page.
        ///
        static void* VirtualToPhysical(volatile void* address);

    private:
        class Pte
        {
        private:
            union
            {
                uint64_t m_p : 1;
                uint64_t m_rw : 1;
                uint64_t m_us : 1;
                uint64_t m_pwt : 1;
                uint64_t m_pcd : 1;
                uint64_t m_a : 1;
                uint64_t m_d : 1;
                uint64_t m_pat : 1;
                uint64_t m_g : 1;
                uint64_t m_ignored : 3;
                uint64_t m_pfn : 40;
                uint64_t m_ignored2: 11;
                uint64_t m_xd : 1;
                uint64_t m_contents;
            };
        };

        /**
         * Retrieve the PTE corresponding to the specified address.
         *
         * @address Address for which the PTE is to be retrieved.
         * @level   Paging heirarchy level to retrieve.
         */
        Pte *GetPte(void *address, int level);

        /**
         * Invalidate the translation lookaside buffer.
         *
         * @process Process whose address space needs to be flused, or nullptr to flush the kernel
         *          address space.
         * @address Address of page to flush, or nullptr if the entire address space is being
         *          flushed. Must be nullptr if process is nullptr.
         */
        static void InvalidateTLB(Process *process = nullptr, void *address = nullptr);

        ///
        /// \brief Mark a region of physical memory as reserved.
        ///
        /// \param physicalAddress  : Base address to reserve.
        /// \param size             : Amount of memory to reserve, in bytes.
        ///
        static void ReservePhysical(void* physicalAddress, size_t size, unsigned align = 0x1000);

        static std::atomic<size_t> m_freePhysical;
        static Lock::Standard m_kernelVirtualLock;
        static void* m_lowPhysicalAddress;
        static Lock::Standard m_physicalLock;
        static unsigned m_physicalPage[32768];
        static std::atomic<size_t> m_totalPhysical;
    };
}