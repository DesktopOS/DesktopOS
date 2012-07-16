/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Kernel support functions
*   Desktop Kernel Core Component
**********************************************************/
#pragma once
#include <runtime.h>

#define KernelExport    __attribute__((visibility("default")))
#define PackedStruct    __attribute__((packed))
#define KDEBUG

namespace Kernel
{
    enum BetaStatus
    {
        VERSION_ALPHA_1 = 1,
        VERSION_BETA_1 = 100,
        VERSION_RC_1 = 1000,
        VERSION_FINAL = 10000
    };

    class DisabledInterruptsRegion : private Uncopyable
    {
    public:
        DisabledInterruptsRegion();
        ~DisabledInterruptsRegion();
    };

    class Interrupts
    {
    public:
        static void Initialize();

    private:
        static void DefaultIsr();
    };

    class Lock
    {
    public:
        class Token
        {
        public:
            Token();

        private:
            unsigned memory;
        };

        Lock(Token& token);
        ~Lock();

    private:
        Token* m_token;
    };

    enum InitializationState
    {
        PHASE_0_PROTECTED,
        PHASE_1_MEMORY,
        PHASE_2_OBJECT,
        PHASE_3_INTERRUPT,
        PHASE_4_SCHEDULER,
        PHASE_5_DRIVERS,
        PHASE_6_COMPLETE
    };

    enum ProcessorType
    {
        ARCHITECTURE_INTEL_I386 = 386,
        PROCESSOR_AMD_UNKNOWN = 20000,
        PROCESSOR_AMD_UNKNOWN_686 = 26000,
        PROCESSOR_AMD_ATHLON = 26250,
        PROCESSOR_AMD_DURON = 26500,
        PROCESSOR_AMD_UNKNOWN_786 = 27000,
        PROCESSOR_AMD_ATHLON_64 = 27250,
        PROCESSOR_AMD_OPTERON = 27500,
        PROCESSOR_INTEL_UNKNOWN = 10000,
        PROCESSOR_INTEL_UNKNOWN_686 = 16000,
        PROCESSOR_INTEL_PENTIUM_PRO = 16250,
        PROCESSOR_INTEL_PENTIUM_II = 16500,
        PROCESSOR_INTEL_PENTIUM_III = 16750,
        PROCESSOR_INTEL_UNKNOWN_786 = 17000,
        PROCESSOR_INTEL_PENTIUM_4 = 17250,
        PROCESSOR_GENERIC_UNKNOWN = 30000,
        PROCESSOR_GENERIC_686 = 36000
    };

    struct Time
    {
        unsigned char second, minute, hour, day, month;
        int year;
    };

    struct Registers
    {
        unsigned eax, ebx, ecx, edx, esp, ebp, esi, edi;
        unsigned cr0, cr2, cr3;
        unsigned short cs, ds, es, fs, gs, ss;
    };

    struct SystemInfo
    {
        ProcessorType architecture;
        ProcessorType processor;
        unsigned totalMemory;
    };

    struct Version
    {
        unsigned major, minor, subminor;
        BetaStatus betaStatus;
    };

    void Breakpoint();

#ifdef KDEBUG
    #define DbgPrintf(...)	kpDebugPrintf(__FILE__, __LINE__, __VA_ARGS__);
#else
    #define DbgPrintf(...)
#endif

    void Reboot();
    void GetCurrentTime(Time* time);
    void GetRegisters(Registers*);
    void GetSystemInformation(SystemInfo* info);
    unsigned GetUptime();
    unsigned GetVersion(Version* version);
    void IdleLoop();
    void kpDebugInit();
    void kpDebugPrintf(const char* filename, int line, const char* message, ...);
    void Panic(const char* message, void* param1 = 0, void* param2 = 0, void* param3 = 0, void* param4 = 0) __attribute__((noreturn));
    void TerminateHandler();

    /**
     * External function declarations for interrupt service routines. These are
     * defined in an assembly function.
     */
    extern "C"
    {
        void DisableInterrupts();
        bool EnableInterrupts();
        bool GetInterruptStatus();
        void isr();
        void isr0();
        void isr1();
        void isr3();
        void isr4();
        void isr5();
        void isr6();
        void isr7();
        void isr8();
        void isr9();
        void isr10();
        void isr11();
        void isr12();
        void isr13();
        void isr14();
        void isr16();
        void irq0();
        void irq1();
        void irq2();
        void irq3();
        void irq4();
        void irq5();
        void irq6();
        void irq7();
        void irq8();
        void irq9();
        void irq10();
        void irq11();
        void irq12();
        void irq13();
        void irq14();
        void irq15();
        void isr80();
        void isr81();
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
        unsigned SystemCall(int, unsigned*);
    }
}