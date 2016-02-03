/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Address space management
*   Muon Kernel Core Component
**********************************************************/
#include <private/memory.h>

namespace Muon::Kernel {

void *GetBaseKernelAddressSpace()
{
    return reinterpret_cast<void*>(0x8000000000000000);
}
}
