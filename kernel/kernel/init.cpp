/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Kernel initialization
*   Muon Kernel Core Component
**********************************************************/
#include <private/kernel.h>

namespace Muon::Kernel::Boot {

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


void SetIdt(struct IdtRegister &reg);


uintptr_t InitialStack[0x200] Aligned(PageSize);
static unsigned numProcessors;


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
    constexpr uint32_t IA32_PAT = 0xc0000277;
    WriteMsr(IA32_PAT, 0x0007040100070406);

    //
    // Allocate a PCB for the processor.
    //
    auto *pcb = new ProcessorControlBlock;
    pcb->Number = numProcessors++;

    //
    // Enable the APIC.
    //
    constexpr uint32_t IA32_APIC_BASE = 0xc000001b;
    constexpr unsigned apicGlobalEnable = 0x800;
    WriteMsr(IA32_APIC_BASE, ReadMsr(IA32_APIC_BASE) | apicGlobalEnable);

    constexpr unsigned spr = 0xf0;
    constexpr uint32_t apicSoftwareEnable = 0x100;
    WriteApicRegister(spr, ReadApicRegister(spr) | apicSoftwareEnable);

    //
    // Set up the GS segment to point to the PCB.
    //
    constexpr uint32_t IA32_GS_BASE = 0xc0000101;
    constexpr uint32_t IA32_KERNEL_GS_BASE = 0xc0000102;
    WriteMsr(IA32_GS_BASE, reinterpret_cast<uint64_t>(pcb));
    WriteMsr(IA32_KERNEL_GS_BASE, reinterpret_cast<uint64_t>(pcb));
}


void InitializeBootProcessor()
{
    ApicBase = reinterpret_cast<volatile uint32_t *>(MapIoSpace(0xfee00000,
                                                                PageSize,
                                                                MemoryPermissions::ReadWrite,
                                                                MemoryCache::StrongUncacheable));

    InitializeProcessor();
}


void InitializeExceptionHandling()
{
    new(&Idt[0]) IdtEntry(IdtEntry::Type::Trap, DivideErrorException);
    new(&Idt[1]) IdtEntry(IdtEntry::Type::Trap, DebugException);
    new(&Idt[2]) IdtEntry(IdtEntry::Type::Trap, NmiInterrupt);
    new(&Idt[3]) IdtEntry(IdtEntry::Type::Trap, BreakpointException);
    new(&Idt[4]) IdtEntry(IdtEntry::Type::Trap, OverflowException);
    new(&Idt[5]) IdtEntry(IdtEntry::Type::Trap, BoundRangeExceededException);
    new(&Idt[6]) IdtEntry(IdtEntry::Type::Trap, InvalidOpcodeException);
    new(&Idt[7]) IdtEntry(IdtEntry::Type::Trap, DeviceNotAvailableException);
    new(&Idt[8]) IdtEntry(IdtEntry::Type::Trap, DoubleFaultException);
    new(&Idt[0xa]) IdtEntry(IdtEntry::Type::Trap, InvalidTssException);
    new(&Idt[0xb]) IdtEntry(IdtEntry::Type::Trap, SegmentNotPresent);
    new(&Idt[0xc]) IdtEntry(IdtEntry::Type::Trap, StackFaultException);
    new(&Idt[0xd]) IdtEntry(IdtEntry::Type::Trap, GeneralProtectionException);
    new(&Idt[0xe]) IdtEntry(IdtEntry::Type::Trap, PageFaultException);
    new(&Idt[0x10]) IdtEntry(IdtEntry::Type::Trap, X87FpuFloatingPointError);
    new(&Idt[0x11]) IdtEntry(IdtEntry::Type::Trap, AlignmentCheckException);
    new(&Idt[0x12]) IdtEntry(IdtEntry::Type::Trap, MachineCheckException);
    new(&Idt[0x13]) IdtEntry(IdtEntry::Type::Trap, SimdFloatingPointException);
    new(&Idt[0x14]) IdtEntry(IdtEntry::Type::Trap, VirtualizationException);
    new(&Idt[0xff]) IdtEntry(IdtEntry::Type::Interrupt, SpuriousInterrupt);
    SetIdt(IdtRegister);

    std::set_terminate(&TerminateHandler);
}
}
