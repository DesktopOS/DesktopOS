/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   DisabledInterruptsRegion RAII class.
*   Desktop Kernel Core Component
**********************************************************/
#include <kernel.h>
using namespace Kernel;

int Interrupts::m_disableCount = 1;


///
/// \brief Disable interrupts.
///
DisabledInterruptsRegion::DisabledInterruptsRegion()
{
    Interrupts::Disable();
}

///
/// \brief Enable interrupts.
///
DisabledInterruptsRegion::~DisabledInterruptsRegion()
{
    Interrupts::Enable();
}