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
    new(&Idt[0]) IdtEntry(IdtEntry::Type::Trap, DivideErrorException);
    new(&Idt[1]) IdtEntry(IdtEntry::Type::Trap, DebugException);
    new(&Idt[2]) IdtEntry(IdtEntry::Type::Trap, NmiInterrupt);
    new(&Idt[3]) IdtEntry(IdtEntry::Type::Trap, BreakpointException);
    new(&Idt[4]) IdtEntry(IdtEntry::Type::Trap, OverflowException);
    new(&Idt[5]) IdtEntry(IdtEntry::Type::Trap, BoundRangeExceededException);
    new(&Idt[6]) IdtEntry(IdtEntry::Type::Trap, InvalidOpcodeException);
    new(&Idt[7]) IdtEntry(IdtEntry::Type::Trap, DeviceNotAvailableException);
    new(&Idt[8]) IdtEntry(IdtEntry::Type::Trap, DoubleFaultException);
    new(&Idt[10]) IdtEntry(IdtEntry::Type::Trap, InvalidTssException);
    new(&Idt[11]) IdtEntry(IdtEntry::Type::Trap, SegmentNotPresent);
    new(&Idt[12]) IdtEntry(IdtEntry::Type::Trap, StackFaultException);
    new(&Idt[13]) IdtEntry(IdtEntry::Type::Trap, GeneralProtectionException);
    new(&Idt[14]) IdtEntry(IdtEntry::Type::Trap, PageFaultException);
    new(&Idt[16]) IdtEntry(IdtEntry::Type::Trap, X87FpuFloatingPointError);
    new(&Idt[17]) IdtEntry(IdtEntry::Type::Trap, AlignmentCheckException);
    new(&Idt[18]) IdtEntry(IdtEntry::Type::Trap, MachineCheckException);
    new(&Idt[19]) IdtEntry(IdtEntry::Type::Trap, SimdFloatingPointException);
    new(&Idt[20]) IdtEntry(IdtEntry::Type::Trap, VirtualizationException);
    SetIdt(IdtRegister);

    std::set_terminate(&TerminateHandler);
}
}
