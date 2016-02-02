/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Architecture-specific support (amd64)
*   Muon Kernel Core Component
**********************************************************/
#pragma once

namespace Muon
{

    class ArchSpecific
    {
        friend class Interrupts;
        friend class Memory;
        friend class Process;
        friend class Scheduler;

    public:
        ///
        /// \brief Perform architecture-specific initialization.
        ///
        /// Initializes the TSS and paging structures.
        ///
        static void Initialize();

    private:
        class InterruptHandlers
        {
            friend class Interrupts;

        private:
            static void DefaultHandler(void* context);
            static void DefaultIsr();
            static void FloatingPointException();
            static void Irq0();
            static void Irq1();
            static void Irq2();
            static void Irq3();
            static void Irq4();
            static void Irq5();
            static void Irq6();
            static void Irq7();
            static void Irq8();
            static void Irq9();
            static void Irq10();
            static void Irq11();
            static void Irq12();
            static void Irq13();
            static void Irq14();
            static void Irq15();
            static void Isr0();
            static void Isr2();
            static void Isr3();
            static void Isr4();
            static void Isr5();
            static void Isr6();
            static void Isr7();
            static void Isr8();
            static void Isr10();
            static void Isr11();
            static void Isr12();
            static void Isr13();
            static void Isr14();
            static void Isr16();
            static void Isr17();
            static void Isr18();
            static void Isr19();
            static void Isr80();
            static void Isr81();
        };

        struct InterruptRequest
        {
            unsigned short low_offset;
            unsigned short selector;
            unsigned char reserved;
            unsigned char settings;
            unsigned short high_offset;
        } PackedStruct;

        enum class InterruptType
        {
            KernelInterrupt = 0x8E,
            KernelTrap = 0x8F,
            UserTrap = 0xEF
        };

        struct IdtRegister
        {
            unsigned short limit;
            InterruptRequest* base;
        } PackedStruct;

        typedef void (*IsrFunction)();

        enum PdeFlags
        {
            Present = 0x1,
            ReadWrite = 0x2,
            UserMode = 0x4,
            Large = 0x80,
            Global = 0x100,
            Full = 0x200
        };        

        static void *GetPml4e(void *address);
        static void *GetPdpte(void *address);
        static void *GetPde(void *address);
        static void *GetPte(void *address);

        static void SetInterruptHandler(int number, IsrFunction isr, InterruptType type);

        ///
        /// \brief Find an available memory range for allocation.
        ///
        /// Called by AllocateKernelVirtual when allocating 4 KB pages.
        ///
        /// \param base         : Base address to begin searching.
        /// \param size         : Size of allocation.
        /// \param doAllocation : Whether to perform the allocation or simply search.
        /// \param permissions  : Permissions for memory range.
        /// \param flags        : Allocation flags.
        ///
        /// \return Address of allocated memory, or next address to check, or 0 on
        ///         failure.
        ///
        static unsigned SmallKernelPageAllocationHelper(unsigned base,
                                                        unsigned size,
                                                        bool doAllocation,
                                                        int permissions,
                                                        int flags);

        static void* m_interruptContext[16];
        static ThreadFunction m_interruptHandlers[16];
        static InterruptRequest m_idt[256];
    };

    struct ElfSymbol
    {
        /**
         * Retrieve the binding type.
         *
         * @return Binding type enumeration value.
         */
        unsigned GetBinding();

        unsigned st_name;
        unsigned char st_info;
        unsigned char st_other;
        unsigned short st_shndx;
        void* st_value;
        size_t st_size;
    } PackedStruct;
}