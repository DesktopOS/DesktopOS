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
        bool m_enabled;
    };

    bool DisableInterrupts();
    void EnableInterrupts();
    void Panic(const char *message) NoReturn;
    uint8_t ReadPort8(uint16_t port);
    uint16_t ReadPort16(uint16_t port);
    uint32_t ReadPort32(uint16_t port);
    void WritePort8(uint16_t port, uint8_t val);
    void WritePort16(uint16_t port, uint16_t val);
    void WritePort32(uint16_t port, uint32_t val);

    extern uintptr_t InitialStack[0x400];
}
