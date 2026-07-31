/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Core kernel support (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdint>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/slist.hpp>
#include <muon/kernel.h>
#include <muon/memory.h>
#include <muon/process.h>
#include <muon/types.h>

namespace Desktop::Kernel
{
    typedef void (*IpiFunction)(void *);

    class InterruptProtection
    {
    public:
        class Region : private boost::noncopyable
        {
        public:
            explicit Region(Irql irql);
            ~Region();
            void Lower();

        private:
            Irql previous;
        };

        static void Lower(Irql irql);
        static Irql Raise(Irql irql);
    };

    struct ProcessorControlBlock
    {
        ProcessorControlBlock(unsigned number);

        ProcessorControlBlock *Self;
        Process *CurrentProcess;
        Thread *CurrentThread;
        Spinlock DpcLock;
        boost::intrusive::slist<Dpc> DpcQueue;
        std::atomic<uint64_t> HyperspaceFlushed;
        std::atomic<uint64_t> HyperspaceFree;
        ThreadRef IdleThread;
        void *IpiContext;
        IpiFunction IpiFunction;
        std::atomic_int IpiOutstandingProcessors;
        std::atomic_uint_fast64_t IpiRequesters;
        std::atomic_uint_fast64_t LastQuantumTick;
        physaddr_t PageDirectory;
        std::atomic_uint_fast64_t Quantum;
        void *Tss;
        unsigned Number;
        uint8_t ApicId;
    };

    ProcessorControlBlock *CurrentPcb();
    int IdleThread(void *context);
    void IpiCall(IpiFunction function, void *context = nullptr);
    void InvokeScheduler(int number);
    void KernelThreadStart();
    ProcessorControlBlock *Pcb(int number);
    void RequestTimer(uint64_t microseconds);
    void UpdateQuantum(ProcessorControlBlock *pcb);
}
