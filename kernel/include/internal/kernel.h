/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Core kernel support (internal)
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <cstdint>
#include <muon/types.h>

namespace Muon::Kernel
{
    class DisabledInterruptsRegion
    {
    public:
        DisabledInterruptsRegion();
        ~DisabledInterruptsRegion();
        DisabledInterruptsRegion(const DisabledInterruptsRegion &) = delete;
        DisabledInterruptsRegion &operator=(const DisabledInterruptsRegion &) = delete;

    private:
        bool enabled;
    };

    bool DisableInterrupts();
    void EnableInterrupts();
    void Panic(const char *message) NoReturn;

    extern uintptr_t InitialStack[0x400];
}
