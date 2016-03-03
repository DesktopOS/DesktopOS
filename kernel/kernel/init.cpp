/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Kernel initialization
*   Muon Kernel Core Component
**********************************************************/
#include <private/kernel.h>

namespace Muon::Kernel::Boot {

struct CpuidRegisters
{
    uint32_t eax;
    uint32_t ebx;
    uint32_t ecx;
    uint32_t edx;
};


struct GdtRegister
{
    uint16_t Limit;
    uint64_t Base;
} Packed(2);


GdtRegister GdtRegister =
{
    .Limit = sizeof(GdtBsp) - 1
};


struct IdtRegister
{
    uint16_t Limit;
    uint64_t Base;
} Packed(2);


IdtRegister IdtRegister =
{
    .Base = reinterpret_cast<uint64_t>(Idt),
    .Limit = sizeof(Idt) - 1
};


uintptr_t InitialStack[0x600] Aligned(PageSize);
static ProcessorControlBlock *nextPcb;
static unsigned numProcessors;


static void CalibrateTimer()
{
    assert(!OneMs);

    //
    // Disable speaker and enable timer 2.
    //
    constexpr uint16_t controlPortB = 0x61;
    WritePort8(controlPortB, (ReadPort8(controlPortB) & ~2) | 1);

    //
    // Set PIT to use counter 2 in binary counter mode with 2x read/write, in one-shot mode.
    //
    constexpr uint16_t picControl = 0x43;
    WritePort8(picControl, 0xb0);

    //
    // 32 ms is represented by 1193181.7 Hz/(1000 ms / 32 ms) = 38182. Setting this value starts the
    // timer.
    //
    constexpr uint16_t counter2 = 0x42;
    WritePort8(counter2, 0x26);
    WritePort8(counter2, 0x95);

    //
    // Start the APIC timer.
    //
    WriteApicRegister(ApicRegister::InitialCount, 0xffffffff);

    //
    // Loop until PIT triggers.
    //
    while ((ReadPort8(controlPortB) & 0x20) == 0);

    //
    // Capture the current count and turn off the timer.
    //
    OneMs = (0xffffffff - ReadApicRegister(ApicRegister::CurrentCount)) / 32;
    WriteApicRegister(ApicRegister::InitialCount, 0);
    DbgPrintf("1 ms: %u cycles (divided by 16)", OneMs);
}


static void Cpuid(unsigned code, CpuidRegisters *cpuid)
{
    asm volatile("cpuid" : "=a"(cpuid->eax), "=b"(cpuid->ebx), "=c"(cpuid->ecx), "=d"(cpuid->edx) : "a"(code));
}


static void InitializeProcessor()
{
    //
    // Initialize the PAT as follows:
    //
    // PAT0 = write-back
    // PAT1 = write-through
    // PAT2 = uncacheable
    // PAT3 = strong-uncacheable
    // PAT4 = write-combine
    // PAT5 = write-through
    // PAT6 = uncacheable
    // PAT7 = strong-uncacheable
    //
    WriteMsr(0xc0000277, 0x0007040100070406);

    //
    // Set up the GS segment to point to the PCB.
    //
    constexpr uint32_t IA32_GS_BASE = 0xc0000101;
    constexpr uint32_t IA32_KERNEL_GS_BASE = 0xc0000102;
    WriteMsr(IA32_GS_BASE, reinterpret_cast<uint64_t>(nextPcb));
    WriteMsr(IA32_KERNEL_GS_BASE, reinterpret_cast<uint64_t>(nextPcb));

    //
    // Enable the APIC.
    //
    WriteApicRegister(ApicRegister::SpuriousInterruptVector,
                      ReadApicRegister(ApicRegister::SpuriousInterruptVector) | 0x100);

    //
    // Unmask the timer, set to one-shot mode, and specify vector d0.
    //
    WriteApicRegister(ApicRegister::LvtTimer, 0xd0);

    //
    // Set the timer divide register to divide by 16.
    //
    WriteApicRegister(ApicRegister::DivideConfiguration, 3);

    if (CurrentPcb()->Number == 0)
    {
        CalibrateTimer();
    }

    //
    // Enable interrupts.
    //
    asm volatile("sti");
}


void InitializeBootProcessor()
{
    CpuidRegisters cpuid;
    Cpuid(0, &cpuid);
    auto maxLeaf = cpuid.eax;

    //
    // Allocate a PCB for the processor.
    //
    nextPcb = new ProcessorControlBlock(numProcessors++);

    //
    // Map the APIC base address (same for each processor).
    //
    ApicBase = reinterpret_cast<volatile uint32_t *>(MapIoSpace(0xfee00000,
                                                                PageSize,
                                                                MemoryPermissions::ReadWrite,
                                                                MemoryCache::StrongUncacheable));

    InitializeProcessor();
}


void InitializeExceptionHandling()
{
    new(&Idt[0]) IdtEntry(IdtEntry::Type::Trap, Exception00);
    new(&Idt[1]) IdtEntry(IdtEntry::Type::Trap, Exception01);
    new(&Idt[2]) IdtEntry(IdtEntry::Type::Interrupt, Exception02, 1);
    new(&Idt[3]) IdtEntry(IdtEntry::Type::Trap, Exception03);
    new(&Idt[4]) IdtEntry(IdtEntry::Type::Trap, Exception04);
    new(&Idt[5]) IdtEntry(IdtEntry::Type::Trap, Exception05);
    new(&Idt[6]) IdtEntry(IdtEntry::Type::Trap, Exception06);
    new(&Idt[7]) IdtEntry(IdtEntry::Type::Trap, Exception07);
    new(&Idt[8]) IdtEntry(IdtEntry::Type::Interrupt, Exception08, 1);
    new(&Idt[0xa]) IdtEntry(IdtEntry::Type::Trap, Exception0a);
    new(&Idt[0xb]) IdtEntry(IdtEntry::Type::Trap, Exception0b);
    new(&Idt[0xc]) IdtEntry(IdtEntry::Type::Trap, Exception0c);
    new(&Idt[0xd]) IdtEntry(IdtEntry::Type::Trap, Exception0d);
    new(&Idt[0xe]) IdtEntry(IdtEntry::Type::Trap, Exception0e);
    new(&Idt[0x10]) IdtEntry(IdtEntry::Type::Trap, X87FpuFloatingPointError);
    new(&Idt[0x11]) IdtEntry(IdtEntry::Type::Trap, Exception11);
    new(&Idt[0x12]) IdtEntry(IdtEntry::Type::Interrupt, Exception12, 1);
    new(&Idt[0x13]) IdtEntry(IdtEntry::Type::Trap, SimdFloatingPointException);
    new(&Idt[0x14]) IdtEntry(IdtEntry::Type::Trap, VirtualizationException);
    new(&Idt[0x20]) IdtEntry(IdtEntry::Type::Interrupt, Interrupt20);
    new(&Idt[0x21]) IdtEntry(IdtEntry::Type::Interrupt, SchedulerInterrupt);
    new(&Idt[0xd0]) IdtEntry(IdtEntry::Type::Interrupt, Interruptd0);
    new(&Idt[0xff]) IdtEntry(IdtEntry::Type::Interrupt, SpuriousInterrupt);
    asm volatile("lidtq %0" :: "m"(IdtRegister));

    std::set_terminate(&TerminateHandler);
}
}
