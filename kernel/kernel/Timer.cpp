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
    : Object(path, flags), m_creationTime(GetMonotonicTicks()), m_maxExpiration(maxExpiration),
    m_minExpiration(minExpiration), m_type(type)
{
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


void Timer::Wait()
{

}
}
