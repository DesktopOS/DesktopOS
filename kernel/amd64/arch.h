/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Architecture-specific support (x86)
*   Desktop Kernel Core Component
**********************************************************/
#pragma once
#include <elf.h>
#include <kernel.h>
#include <memory.h>
#include <process.h>

namespace Kernel
{
    static const unsigned PageSize = 0x1000;

    class ArchSpecific
    {
        friend class Interrupts;
        friend class Memory;
        friend class Process;
        friend class Scheduler;
        friend void Panic(const char*);

    public:
        ///
        /// \brief Perform architecture-specific initialization.
        ///
        /// Initializes the TSS and paging structures.
        ///
        static void Initialize();

    private:

        struct GdtRegister
        {
            uint16_t limit;
            uint64_t base;
        } PackedStruct;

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

        struct Pte
        {
            uint64_t Present : 1;
            uint64_t Write : 1;
            uint64_t Supervisor : 1;
            uint64_t WriteThrough : 1;
            uint64_t CacheDisable : 1;
            uint64_t Accessed : 1;
            uint64_t Ignored : 1;
            uint64_t Reserved : 1;
            uint64_t Ignored2: 4;
            uint64_t Pfn : 40;
            uint64_t Ignored3: 11;
            uint64_t Nx : 1;
        } PackedStruct;

        struct Tss
        {
            uint32_t Reserved;
            uint64_t Rsp0;
            uint64_t Rsp1;
            uint64_t Rsp2;
            uint64_t Reserved2;
            uint64_t Ist1;
            uint64_t Ist2;
            uint64_t Ist3;
            uint64_t Ist4;
            uint64_t Ist5;
            uint64_t Ist6;
            uint64_t Ist7;
            uint64_t Reserved3;
            uint16_t Reserved4;
            uint16_t IoMapAddress;
        } PackedStruct;

        static void *GetPml4e(void *address);
        static void *GetPdpte(void *address);
        static void *GetPde(void *address);
        static void *GetPte(void *address);

        static void PanicWrite(const char* message);
        static void PanicWriteChar(char c);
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

        //static const size_t AddressMask = 0x
        static uint8_t m_gdt[32] AlignStruct(16);
        static GdtRegister m_gdtRegister;
        static void* m_interruptContext[16];
        static ThreadFunction m_interruptHandlers[16];
        static InterruptRequest m_idt[256];
        static volatile Pte m_kernelPdpt[512] AlignStruct(PageSize);
        static volatile Pte m_kernelPml4[512] AlignStruct(PageSize);
        static unsigned short* m_panicFramebuffer;
        static int m_panicX;
        static int m_panicY;
        static Tss m_tss;
    };

    struct ElfSymbol
    {
        enum class BindingType
        {
            STB_LOCAL = 0,
            STB_GLOBAL = 1,
            STB_WEAK = 2,
            STB_LOOS = 10,
            STB_HIOS = 12,
            STB_LOPROC = 13,
            STB_HIPROC = 15
        };

        /**
         * Retrieve the binding type.
         *
         * @return Binding type enumeration value.
         */
        BindingType GetBinding();

        unsigned st_name;
        unsigned char st_info;
        unsigned char st_other;
        unsigned short st_shndx;
        void* st_value;
        size_t st_size;
    } PackedStruct;
}