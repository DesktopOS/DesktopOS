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


void KernelInitialize()
{
    new(&Idt[0]) IdtEntry(IdtEntry::Type::Trap, DivideErrorHandler);
    new(&Idt[1]) IdtEntry(IdtEntry::Type::Trap, DebugHandler);
    new(&Idt[2]) IdtEntry(IdtEntry::Type::Trap, NmiHandler);
    new(&Idt[3]) IdtEntry(IdtEntry::Type::Trap, BreakpointHandler);
    new(&Idt[4]) IdtEntry(IdtEntry::Type::Trap, OverflowHandler);
    new(&Idt[5]) IdtEntry(IdtEntry::Type::Trap, BoundRangeExceededHandler);
    new(&Idt[6]) IdtEntry(IdtEntry::Type::Trap, InvalidOpcodeHandler);
    new(&Idt[7]) IdtEntry(IdtEntry::Type::Trap, DeviceNotAvailableHandler);
    new(&Idt[8]) IdtEntry(IdtEntry::Type::Trap, DoubleFaultHandler);
    new(&Idt[9]) IdtEntry(IdtEntry::Type::Trap, CoprocessorSegmentOverrunHandler);
    new(&Idt[10]) IdtEntry(IdtEntry::Type::Trap, InvalidTssHandler);
    new(&Idt[11]) IdtEntry(IdtEntry::Type::Trap, SegmentNotPresentHandler);
    new(&Idt[12]) IdtEntry(IdtEntry::Type::Trap, StackFaultHandler);
    new(&Idt[13]) IdtEntry(IdtEntry::Type::Trap, GeneralProtectionHandler);
    new(&Idt[14]) IdtEntry(IdtEntry::Type::Trap, PageFaultHandler);
    new(&Idt[16]) IdtEntry(IdtEntry::Type::Trap, X87FpuFloatingPointHandler);
    new(&Idt[17]) IdtEntry(IdtEntry::Type::Trap, AlignmentCheckHandler);
    new(&Idt[18]) IdtEntry(IdtEntry::Type::Trap, MachineCheckHandler);
    new(&Idt[19]) IdtEntry(IdtEntry::Type::Trap, SimdFloatingPointHandler);
    new(&Idt[20]) IdtEntry(IdtEntry::Type::Trap, VirtualizationHandler);
    SetIdt(IdtRegister);

    std::set_terminate(&TerminateHandler);
}
}
