/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Paging support
*   Muon Kernel Core Component
**********************************************************/
#include <private/memory.h>

namespace Muon::Kernel {

volatile Pte KernelPdpt[512] Aligned(PageSize);
volatile Pte KernelPml4[512] Aligned(PageSize);
}
