/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Paging support
*   Muon Kernel Core Component
**********************************************************/
#include <memory.h>
using namespace Kernel;

void* Memory::AllocateKernelVirtual(size_t size, int permissions, int flags, void* base)
{
    return nullptr;
}

Memory::Pte *Memory::GetPte(void *address, int level)
{
    return nullptr;
}
