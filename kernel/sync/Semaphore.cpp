/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Semaphore class
*   Muon Kernel Core Component
**********************************************************/
#include <private/sync.h>

namespace Muon::Kernel {

Semaphore::Semaphore(int initialCount, int maxCount, const std::string &path, CreateFlags flags)
    : Object(path, flags), m_count(initialCount), m_maxCount(maxCount)
{
    if ((initialCount < 0) || (maxCount <= 0) || (initialCount > maxCount))
    {
        throw InvalidParameterException();
    }
}


SemaphoreRef Semaphore::Create(int initialCount,
                               int maxCount,
                               const std::string &path,
                               CreateFlags flags)
{
    if (IsSet(flags, CreateFlags::CreateOnly | CreateFlags::OpenOnly))
    {
        throw InvalidParameterException();
    }

    if (path.empty())
    {
        if (IsSet(flags, CreateFlags::OpenOnly))
        {
            throw InvalidParameterException();
        }

        return (new Semaphore(initialCount, maxCount, path, flags))->MakeShared<Semaphore>();
    }

    if (IsSet(flags, CreateFlags::CreateOnly))
    {
        return (new Semaphore(initialCount, maxCount, path, flags))->MakeShared<Semaphore>();
    }
    else if (IsSet(flags, CreateFlags::OpenOnly))
    {
        return Open<Semaphore>(path);
    }
    else
    {
        try
        {
            return Open<Semaphore>(path);
        }
        catch (NotFoundException)
        {
            return (new Semaphore(initialCount, maxCount, path, flags))->MakeShared<Semaphore>();
        }
    }
}


int Semaphore::Release(int count)
{
    if (count <= 0)
    {
        throw InvalidParameterException();
    }

    for (;;)
    {
        int previous = m_count;
        if ((previous + count) > m_maxCount)
        {
            throw OutOfBoundsException();
        }

        if (m_count.compare_exchange_weak(previous,
                                          previous + count,
                                          std::memory_order_acquire,
                                          std::memory_order_relaxed))
        {
            Wake(std::min(-previous, count));
            return previous;
        }

        _mm_pause();
    }
}


bool Semaphore::TryWait()
{
    for (;;)
    {
        int previous = m_count;
        if (previous <= 0)
        {
            return false;
        }

        if (m_count.compare_exchange_weak(previous,
                                          previous - 1,
                                          std::memory_order_acquire,
                                          std::memory_order_relaxed))
        {
            return true;
        }

        _mm_pause();
    }
}


void Semaphore::Wait()
{
    for (;;)
    {
        int previous = m_count;
        if (m_count.compare_exchange_weak(previous,
                                          previous - 1,
                                          std::memory_order_acquire,
                                          std::memory_order_relaxed))
        {
            if (previous <= 0)
            {
                Block();
            }

            return;
        }

        _mm_pause();
    }
}
}
