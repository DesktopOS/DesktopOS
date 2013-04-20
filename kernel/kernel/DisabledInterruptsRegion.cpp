/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   DisabledInterruptsRegion RAII class.
*   Desktop Kernel Core Component
**********************************************************/
#include <kernel.h>
using namespace Kernel;

volatile int Interrupts::m_disableCount = 1;


///
/// \brief Disable interrupts.
///
DisabledInterruptsRegion::DisabledInterruptsRegion()
{
    Interrupts::Disable();
    std::atomic_thread_fence(std::memory_order_seq_cst);
}

///
/// \brief Enable interrupts.
///
DisabledInterruptsRegion::~DisabledInterruptsRegion()
{
    std::atomic_thread_fence(std::memory_order_seq_cst);
    Interrupts::Enable();
}