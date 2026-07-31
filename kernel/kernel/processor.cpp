/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Processor support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/kernel.h>

namespace Desktop::Kernel
{

    uint_fast32_t NumProcessors;
    std::vector<ProcessorControlBlock *> *Processors;

    ProcessorControlBlock *CurrentPcb()
    {
        ProcessorControlBlock *pcb;
        asm volatile("mov %%gs:0, %0" : "=r"(pcb));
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

    void IpiCall(IpiFunction function, void *context)
    {
        //
        // When only one processor is active, call the IPI routine directly.
        //
        if (NumProcessors <= 1)
        {
            InterruptProtection::Region ipr(Irql::Ipi);
            (*function)(context);
            return;
        }

        InterruptProtection::Region ipr(Irql::Sync);

        CurrentPcb()->IpiContext = context;
        CurrentPcb()->IpiFunction = function;
        CurrentPcb()->IpiOutstandingProcessors = 0;

        for (int i = 0; i < NumProcessors; ++i)
        {
            ++CurrentPcb()->IpiOutstandingProcessors;

            //
            // Inform the target processor that this processor is requesting an IPI.
            //
            Pcb(i)->IpiRequesters.fetch_or(1L << i, std::memory_order_relaxed);
        }

        SendIpiToAll(IpiVector);

        //
        // Wait until all processors have finished processing the IPI.
        //
        while (CurrentPcb()->IpiOutstandingProcessors.load(std::memory_order_acquire) != 0)
        {
            _mm_pause();
        }

        CurrentPcb()->IpiContext = nullptr;
        CurrentPcb()->IpiFunction = nullptr;
    }

    void IpiHandler(TrapFrame *frame)
    {
        while (CurrentPcb()->IpiRequesters)
        {
            //
            // Find the first set bit. The index of each set bit represents a requesting processor.
            //
            auto i = __builtin_ctzl(CurrentPcb()->IpiRequesters);

            //
            // Clear the requesting bit.
            //
            CurrentPcb()->IpiRequesters.fetch_xor(1L << i, std::memory_order_relaxed);

            //
            // Call the IPI function and then notify the requesting processor that we are done.
            //
            (*Pcb(i)->IpiFunction)(Pcb(i)->IpiContext);
            --Pcb(i)->IpiOutstandingProcessors;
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
        asm volatile("wrmsr" ::"c"(reg), "d"(hi), "a"(lo));
    }

    ProcessorControlBlock::ProcessorControlBlock(unsigned number)
        : Self(this), CurrentProcess(nullptr), CurrentThread(nullptr), DpcLock(Irql::High),
          HyperspaceFlushed(UINT64_MAX), HyperspaceFree(UINT64_MAX), IpiRequesters(0), Number(number)
    {
    }
}
