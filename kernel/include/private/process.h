/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Process manager (private)
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <deque>
#include <list>
#include <internal/boot.h>
#include <internal/kernel.h>
#include <internal/memory.h>
#include <internal/object.h>
#include <muon/object.h>
#include <muon/process.h>
#include <muon/runtime.h>


namespace Muon::Kernel
{
    int IdleThread(void *context);
    void SchedulerDpc(TrapFrame *frame);

    constexpr int MaxPriority = 8;
    extern std::atomic<unsigned> NextId;
    extern std::deque<Thread *> *RunQueue[MaxPriority];
}
