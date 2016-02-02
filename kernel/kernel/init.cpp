/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Kernel initialization
*   Muon Kernel Core Component
**********************************************************/
#include <MuonKernel.h>

void Kernel::Initialize()
{
    set_terminate(&TerminateHandler);
}
