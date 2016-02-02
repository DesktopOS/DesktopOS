/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   DisabledInterruptsRegion RAII class
*   Muon Kernel Core Component
**********************************************************/
#include <internal/kernel.h>

namespace Muon::Kernel {

DisabledInterruptsRegion::DisabledInterruptsRegion()
{
    m_enabled = DisableInterrupts();
}

DisabledInterruptsRegion::~DisabledInterruptsRegion()
{
    if (m_enabled)
    {
        EnableInterrupts();
    }
}
}
