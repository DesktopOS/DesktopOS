/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Process manager (internal)
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <muon/kernel.h>


namespace Muon::Kernel
{
    void SchedulerDpcRoutine(TrapFrame *frame, void *context);
}
