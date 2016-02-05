/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   DisabledInterruptsRegion class
*   Muon Kernel Core Component
**********************************************************/
#include <private/kernel.h>

namespace Muon::Kernel {

DisabledInterruptsRegion::DisabledInterruptsRegion()
{
    enabled = DisableInterrupts();
}


DisabledInterruptsRegion::~DisabledInterruptsRegion()
{
    if (enabled)
    {
        EnableInterrupts();
    }
}
}
