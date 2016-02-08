/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Address space management
*   Muon Kernel Core Component
**********************************************************/
#include <private/memory.h>

namespace Muon::Kernel {

void *GetBaseKernelAddress()
{
    return reinterpret_cast<void *>(0xffff800000000000);
}
}
