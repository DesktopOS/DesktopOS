/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Architecture-specific support (x86)
*   Desktop Kernel Core Component
**********************************************************/
#pragma once
#include <process.h>

namespace Kernel
{
    class ArchSpecific
    {
        friend class Interrupts;
        friend class Memory;
        friend class Process;
        friend class Scheduler;

    public:
        static void* GetBaseKernelAddressSpace();
        static void Initialize();

    private:
        struct GdtRegister
        {
            const unsigned short limit;
            const unsigned* base;
        } __attribute__ ((packed));

        struct InterruptRequest
        {
            unsigned short low_offset;
            unsigned short selector;
            unsigned char reserved;
            unsigned char settings;
            unsigned short high_offset;
        } __attribute__ ((packed));

        enum class InterruptType
        {
            KernelInterrupt = 0x8F, //0x8E,
            KernelTrap = 0x8F,
            UserTrap = 0xEF
        };

        struct IdtRegister
        {
            unsigned short limit;
            InterruptRequest* base;
        } __attribute__ ((packed));

        enum PdeFlags
        {
            Present = 0x1,
            ReadWrite = 0x2,
            UserMode = 0x4,
            Large = 0x80,
            Global = 0x100,
            Full = 0x200
        };

        struct TSS
        {
            unsigned short backlink, __blh;
            unsigned esp0;
            unsigned short ss0, __ss0h;
            unsigned esp1;
            unsigned short ss1, __ss1h;
            unsigned esp2;
            unsigned short ss2, __ss2h;
            unsigned cr3;
            unsigned eip;
            unsigned eflags;
            unsigned eax, ecx, edx, ebx;
            unsigned esp, ebp, esi, edi;
            unsigned short es, __esh;
            unsigned short cs, __csh;
            unsigned short ss, __ssh;
            unsigned short ds, __dsh;
            unsigned short fs, __fsh;
            unsigned short gs, __gsh;
            unsigned short ldt, __ldth;
            unsigned short trace, bitmap;
        };

        static void InvalidateTLBPage(void* address);
        static void InvalidateTLBUser();
        static void SetInterruptHandler(int number, ThreadFunction isr, InterruptType type);

        static unsigned SmallKernelPageAllocationHelper(unsigned base,
                                                        unsigned size,
                                                        bool doAllocation,
                                                        int permissions,
                                                        int flags);

        static unsigned m_gdt[12] __attribute__((aligned(8)));
        static GdtRegister m_gdtr;
        static ThreadFunction m_interruptHandlers[256];
        static InterruptRequest m_idt[256];
        static unsigned m_kernelPageDir[1024] __attribute__((aligned(0x1000)));
        static unsigned m_physicalToVirtualPT[1024] __attribute__((aligned(0x1000)));
        static TSS m_tss;
    };
}