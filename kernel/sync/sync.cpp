/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Synchronization support
*   Muon Kernel Core Component
**********************************************************/
#include <MuonKernel.h>

void Sync::Sleep(long long time)
{
    Timer::Create("", time)->Wait();
}
