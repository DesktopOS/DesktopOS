/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Object manager (internal)
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <cstdint>
#include <memory>
#include <muon/object.h>
#include <muon/process.h>
#include <muon/types.h>

namespace Muon::Kernel
{
    struct WaitBlock
    {
        WaitBlock(ObjectRef object, Thread *thread, int number);

        ObjectRef Object;
        Thread *Thread;
        int Number;
        bool Signalled;
    };

    typedef std::shared_ptr<WaitBlock> WaitBlockRef;
}
