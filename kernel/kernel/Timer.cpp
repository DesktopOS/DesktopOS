/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Timer class
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/kernel.h>

namespace Desktop::Kernel
{

    Timer::Timer(const std::string &path, InternalFlags flags)
        : Object(path, flags), m_maxExpiration(0), m_minExpiration(0)
    {
        InitializationComplete();
    }

    Timer::~Timer()
    {
    }

    TimerRef Timer::Create(const std::string &path, CreateFlags flags)
    {
        if (IsSet(flags, CreateFlags::CreateOnly | CreateFlags::OpenOnly) ||
            IsSet(flags, CreateFlags::Directory))
        {
            throw InvalidParameterException();
        }

        InternalFlags internal = InternalFlags::WaitableNotify;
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

            return (new Timer(path, internal))->MakeShared<Timer>();
        }

        if (IsSet(flags, CreateFlags::CreateOnly))
        {
            return (new Timer(path, internal))->MakeShared<Timer>();
        }
        else if (IsSet(flags, CreateFlags::OpenOnly))
        {
            return Open<Timer>(path);
        }
        else
        {
            try
            {
                return Open<Timer>(path);
            }
            catch (NotFoundException)
            {
                return (new Timer(path, internal))->MakeShared<Timer>();
            }
        }
    }

    uint64_t Timer::GetMaxExpiration() const
    {
        return m_maxExpiration;
    }

    uint64_t Timer::GetMinExpiration() const
    {
        return m_minExpiration;
    }

    void Timer::Set(Type type, uint64_t minExpiration, uint64_t maxExpiration)
    {
        if (!maxExpiration)
        {
            maxExpiration = minExpiration;
        }

        if (maxExpiration < minExpiration)
        {
            throw InvalidParameterException();
        }

        //
        // If an expiration time is non-zero, the timer is active. Active timers cannot be set.
        //
        if ((m_minExpiration != 0) || (m_maxExpiration != 0))
        {
            throw InvalidOperationException();
        }

        //
        // Reset timer to unsignalled state. After this point, any thread attempting to wait on this
        // timer will block.
        //
        Unsignal();

        //
        // All timer operations are protected by the timer queue lock.
        //
        {
            Lock::Region lock(TimerQueueLock);

            m_creationTime = GetMonotonicTicks();
            m_type = type;

            switch (type)
            {
            case Type::Absolute:
                m_minExpiration = minExpiration;
                m_maxExpiration = maxExpiration;
                break;

            case Type::Relative:
                //
                // Expiration times are always tracked as absolute times.
                //
                m_minExpiration = m_creationTime + minExpiration;
                m_maxExpiration = m_creationTime + maxExpiration;
                break;

            default:
                assert(false);
            }
        }

        //
        // If the timer expiration is before the current time, signal the timer.
        //
        if (m_minExpiration <= m_creationTime)
        {
            m_minExpiration = 0;
            m_maxExpiration = 0;
            Signal();
            return;
        }

        //
        // Insert into timer queues and take a reference, which will be closed when the timer is
        // expired.
        //
        Reference();

        {
            Lock::Region lock(TimerQueueLock);
            TimerQueueMax.insert(*this);
            TimerQueueMin.insert(*this);
        }

        //
        // Make sure the CPU will fire its timer no later than the maximum expiration time.
        //
        RequestTimer(m_maxExpiration);
    }
}
