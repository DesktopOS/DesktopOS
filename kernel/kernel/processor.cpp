/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Processor support
*   Muon Kernel Core Component
**********************************************************/
#include <private/kernel.h>

namespace Muon::Kernel {

uint_fast32_t NumProcessors;
std::vector<ProcessorControlBlock *> *Processors;


ProcessorControlBlock *CurrentPcb()
{
    ProcessorControlBlock *pcb;
    asm volatile("mov %%gs:0, %0" : "=r" (pcb));
    return pcb;
}


int IdleThread(void *context)
{
    //
    // Release the AP startup lock once this thread is running and the boot stack is no longer
    // needed by this processor.
    //
    *reinterpret_cast<bool *>(context) = true;

    for (;;)
    {
        asm volatile("hlt");
    }
}


void InvokeScheduler(int number)
{

    SendIpi(SchedulerVector, Pcb(number)->ApicId);
}


ProcessorControlBlock *Pcb(int number)
{
    if (number == -1)
    {
        return CurrentPcb();
    }
    else
    {
        return Processors->at(number);
    }
}


uint_fast32_t ProcessorCount()
{
    return NumProcessors;
}


uint64_t ReadMsr(uint32_t reg)
{
    union
    {
        struct
        {
            uint32_t lo;
            uint32_t hi;
        };

        uint64_t value;
    } u;

    asm volatile("rdmsr" : "=d"(u.hi), "=a"(u.lo) : "c"(reg));
    return u.value;
}


void WriteMsr(uint32_t reg, uint64_t value)
{
    uint32_t hi = value >> 32;
    uint32_t lo = value & 0xffffffff;
    asm volatile("wrmsr" :: "c"(reg), "d"(hi), "a"(lo));
}


ProcessorControlBlock::ProcessorControlBlock(unsigned number)
    : Self(this), CurrentProcess(nullptr), CurrentThread(nullptr), DpcLock(Irql::High),
    Number(number)
{
}
}
