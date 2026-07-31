/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Semaphore class
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/sync.h>

namespace Desktop::Kernel
{

    Semaphore::Semaphore(int initialCount, int maxCount, const std::string &path, InternalFlags flags)
        : Object(path, flags, initialCount), m_maxCount(maxCount)
    {
        InitializationComplete();
    }

    SemaphoreRef Semaphore::Create(int initialCount,
                                   int maxCount,
                                   const std::string &path,
                                   CreateFlags flags)
    {
        if ((initialCount < 0) || (maxCount <= 0) || (initialCount > maxCount) ||
            IsSet(flags, CreateFlags::CreateOnly | CreateFlags::OpenOnly) ||
            IsSet(flags, CreateFlags::Directory))
        {
            throw InvalidParameterException();
        }

        InternalFlags internal = InternalFlags::WaitableSync;
        if (IsSet(flags, CreateFlags::Persistent))
        {
            internal |= InternalFlags::Persistent;
        }

        if (path.empty())
        {
            if (IsSet(flags, CreateFlags::OpenOnly))
            {
                throw InvalidParameterException();
            }

            return (new Semaphore(initialCount, maxCount, path, internal))->MakeShared<Semaphore>();
        }

        if (IsSet(flags, CreateFlags::CreateOnly))
        {
            return (new Semaphore(initialCount, maxCount, path, internal))->MakeShared<Semaphore>();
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
                return (new Semaphore(initialCount, maxCount, path, internal))->MakeShared<Semaphore>();
            }
        }
    }

    int Semaphore::Release(int count)
    {
        return Signal(count, m_maxCount);
    }
}
