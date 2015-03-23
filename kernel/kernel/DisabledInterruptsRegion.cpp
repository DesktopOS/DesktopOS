/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   DisabledInterruptsRegion RAII class.
*   Desktop Kernel Core Component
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
