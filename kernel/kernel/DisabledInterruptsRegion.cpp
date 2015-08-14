/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   DisabledInterruptsRegion RAII class.
*   Muon Kernel Core Component
**********************************************************/
#include <kernel.h>
using namespace Kernel;


DisabledInterruptsRegion::DisabledInterruptsRegion()
{
    m_enabled = Interrupts::Disable();
}

DisabledInterruptsRegion::~DisabledInterruptsRegion()
{
    if (m_enabled)
    {
        Interrupts::Enable();
    }
}
