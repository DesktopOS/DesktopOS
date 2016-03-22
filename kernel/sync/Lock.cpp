/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Lock class
*   Muon Kernel Core Component
**********************************************************/
#include <private/sync.h>

namespace Muon::Kernel {


Lock::~Lock()
{
}


Lock::Region::Region(Lock &lock, Access access)
    : m_lock(&lock)
{
    m_lock->Acquire(access);
}


Lock::Region::~Region()
{
    m_lock->Release();
}
}
