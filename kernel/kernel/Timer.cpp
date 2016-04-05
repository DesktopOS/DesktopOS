/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Timer class
*   Muon Kernel Core Component
**********************************************************/
#include <private/kernel.h>

namespace Muon::Kernel {

Timer::Timer(Type type,
             uint64_t minExpiration,
             uint64_t maxExpiration,
             const std::string &path,
             CreateFlags flags)
    : Object(path, flags), m_creationTime(GetMonotonicTicks()), m_type(type)
{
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

    //
    // If the timer expiration is before the current time, leave the timer in the signalled state.
    //
    if (m_minExpiration <= m_creationTime)
    {
        return;
    }

    Unsignal();
    Reference();

    {
        Lock::Region lock(TimerQueueLock);
        TimerQueue->push(this);
    }

    //
    // Make sure the CPU will fire its timer no later than the maximum expiration time.
    //
    RequestTimer(m_maxExpiration);
}


Timer::~Timer()
{
}


TimerRef Timer::Create(Type type,
                       uint64_t minExpiration,
                       uint64_t maxExpiration,
                       const std::string &path,
                       CreateFlags flags)
{
    if (maxExpiration < minExpiration)
    {
        throw InvalidParameterException();
    }

    if ((type != Type::Absolute) && (type != Type::Relative))
    {
        throw InvalidParameterException();
    }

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

        return (new Timer(type, minExpiration, maxExpiration, path, flags))->MakeShared<Timer>();
    }

    if (IsSet(flags, CreateFlags::CreateOnly))
    {
        return (new Timer(type, minExpiration, maxExpiration, path, flags))->MakeShared<Timer>();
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
            return (new Timer(type, minExpiration, maxExpiration, path, flags))->MakeShared<Timer>();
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


void Timer::Process(void *context)
{
    assert(CurrentPcb()->Number == 0);

    auto now = GetMonotonicTicks();

    TimerQueueLock.Acquire();
    while (!TimerQueue->empty())
    {
        auto timer = TimerQueue->top();

        //
        // Stop processing timers once the minimum expiration time is beyond the current time. The
        // timer queue is sorted by minimum expiration time.
        //
        if (timer->GetMinExpiration() > now)
        {
            return;
        }

        TimerQueue->pop();
        TimerQueueLock.Release();

        //
        // Signal the timer, thereby awakening all waiters.
        //
        timer->Signal();

        //
        // Release the reference that was taken when the timer was added to the queue.
        //
        timer->Close();

        TimerQueueLock.Acquire();
    }
    TimerQueueLock.Release();
}
}
