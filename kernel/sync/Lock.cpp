/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Lock class
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/sync.h>

namespace Desktop::Kernel
{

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
        if (m_lock)
        {
            m_lock->Release();
        }
    }

    void Lock::Region::Release()
    {
        m_lock->Release();
        m_lock = nullptr;
    }
}
