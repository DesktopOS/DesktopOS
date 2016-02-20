/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Lock class
*   Muon Kernel Core Component
**********************************************************/
#include <private/sync.h>

namespace Muon::Kernel {


Lock::Region::Region(Lock &_lock, Access access)
    : lock(&_lock)
{
    lock->Acquire(access);
}


Lock::Region::~Region()
{
    lock->Release();
}
}
