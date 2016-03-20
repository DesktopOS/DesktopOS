/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   I/O initialization
*   Muon Kernel Core Component
**********************************************************/
#include <private/io.h>

namespace Muon::Kernel::Boot {


void InitializeConsole()
{
    Console = Object::Open("/System/Devices/Console");
}


void InitializeIo()
{
    KernelExecutable.ProcessDynamic();
    Modules.push_back(KernelExecutable);
}
}
