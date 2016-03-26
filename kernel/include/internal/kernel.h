/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Core kernel support (internal)
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <cstdint>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/slist.hpp>
#include <muon/kernel.h>
#include <muon/memory.h>
#include <muon/process.h>
#include <muon/types.h>


namespace Muon::Kernel
{
    class InterruptProtection
    {
    public:
        class Region : private boost::noncopyable
        {
        public:
            explicit Region(Irql irql);
            ~Region();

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
        uint8_t ApicId;
        Process *CurrentProcess;
        Thread *CurrentThread;
        Spinlock DpcLock;
        boost::intrusive::slist<Dpc> DpcQueue;
        ThreadRef IdleThread;
        unsigned Number;
        physaddr_t PageDirectory;
        void *Tss;
    };


    ProcessorControlBlock *CurrentPcb();
    int IdleThread(void *context);
    void InvokeScheduler();
    void KernelThreadStart();
}
