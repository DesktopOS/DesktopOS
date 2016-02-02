/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Stack support
*   Muon Kernel Core Component
**********************************************************/
#include <internal/kernel.h>
#include <internal/memory.h>

namespace Muon::Kernel {

uintptr_t InitialStack[0x400] Aligned(PageSize);
}
