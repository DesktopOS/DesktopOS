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
        friend void Panic(const char*);

    public:
        static void* GetBaseKernelAddressSpace();
        static void Initialize();

    private:
        struct GdtRegister
        {
            const unsigned short limit;
            const unsigned* base;
        } __attribute__ ((packed));

        class InterruptHandlers
        {
            friend class Interrupts;

        private:
            static void DefaultIsr();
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
            static void Isr1();
            static void Isr2();
            static void Isr3();
            static void Isr4();
            static void Isr5();
            static void Isr6();
            static void Isr7();
            static void Isr8();
            static void Isr9();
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

            void isr_divide_error();
            void isr_debug_exceptions();
            void isr_breakpoint();
            void isr_overflow();
            void isr_bounds_check();
            void isr_invalid_opcode();
            void isr_coprocessor_not_available();
            void isr_double_fault();
            void isr_coprocessor_segment_overrun();
            void isr_invalid_tss();
            void isr_segment_not_present();
            void isr_stack_exception();
            void isr_general_protection_exception(unsigned);
            void isr_coprocessor_error();
            void isr_keyboard();
            void isr_irq2();
            void isr_com2();
            void isr_com1();
            void isr_lpt2();
            void isr_floppy_disk_drive();
            void isr_lpt1();
            void isr_cmos_real_time_clock();
            void isr_irq9();
            void isr_irq10();
            void isr_irq11();
            void isr_mouse();
            void isr_numeric_coprocessor();
            void isr_hard_disk_drive();
            void isr_irq15();
            void isr_syscall();
        };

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
        static void PanicWrite(const char* message);
        static void PanicWriteChar(char c);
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
        static unsigned short* m_panicFramebuffer;
        static int m_panicX;
        static int m_panicY;
        static unsigned m_physicalToVirtualPT[1024] __attribute__((aligned(0x1000)));
        static TSS m_tss;
    };
}