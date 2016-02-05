/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Input/output support (internal)
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <cstdint>

namespace Muon::Kernel
{
    uint8_t ReadPort8(uint16_t port);
    uint16_t ReadPort16(uint16_t port);
    uint32_t ReadPort32(uint16_t port);
    void WritePort8(uint16_t port, uint8_t val);
    void WritePort16(uint16_t port, uint16_t val);
    void WritePort32(uint16_t port, uint32_t val);
}
