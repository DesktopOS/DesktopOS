/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   RaisedIrql RAII class
*   Muon Kernel Core Component
**********************************************************/
#include <private/kernel.h>

namespace Muon::Kernel {

RaisedIrql::RaisedIrql(Irql irql)
{
    asm volatile("mov %%cr8, %0; mov %1, %%cr8" : "=r"(previous) : "r"(irql));
    assert(previous <= irql);
}


RaisedIrql::~RaisedIrql()
{
    asm volatile("mov %0, %%cr8" :: "r"(previous));
}
}
