/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Timer object
*   Desktop Kernel Core Component
**********************************************************/
#include <exceptions.h>
#include <process.h>
#include <sync.h>
using namespace Kernel;


///
/// \brief Initialize the timer.
///
/// \param time     : Time in milliseconds.
/// \param flags    : Timer initialization flags.
///
Timer::Timer(long long time, int flags)
    : Object(flags), m_initialTime(time), m_remainingTime(time)
{
    if (time)
    {
        m_blockCount = 1;
        Reference();
        Scheduler::m_timers->push_back(this);
    }
    else
    {
        m_blockCount = 0;
    }
}

///
/// \brief Create or open an existing timer.
///
/// Responsible for enforcing CreateObjectMode options, instantiating
/// timers, and placing them into the object namespace.
///
/// \param path         : Full path to timer to open or create.
/// \param count        : Timer count.
/// \param flags        : Flags to pass to the timer constructor.
/// \param createMode   : Whether the object should be created and/or opened.
///
/// \throw AlreadyExistsException       : An object with the same name already
///                                       exists.
/// \throw IncorrectTypeException       : An object was found, but was not a
///                                       timer.
/// \throw InvalidParameterException    : The createMode is not valid.
/// \throw NotADirectoryException       : The parent specified for the timer is
///                                       not a directory.
/// \throw NotFoundException            : The timer was not found.
///
/// \return RAII wrapper around the timer.
///
TimerRAII Timer::Create(const std::string& path,
                        long long time,
                        int flags,
                        CreateObjectMode createMode)
{
    if (path.empty())
	{
		if ((createMode != CreateObjectMode::CreateOnly) &&
            (createMode != CreateObjectMode::OpenOrCreate))
		{
			throw InvalidParameterException();
		}

        return (new Timer(time, flags))->MakeShared();
	}

    {
        Lock lock(ObjectManager::GlobalLock);
        bool alreadyExists, isDirectory;
        auto token = ObjectManager::ValidatePath(path, &alreadyExists, &isDirectory);

        if (alreadyExists)
        {
            if (createMode == CreateObjectMode::CreateOnly)
            {
                throw AlreadyExistsException();
            }
            else
            {
                auto object = std::dynamic_pointer_cast<Timer>(
                    ObjectManager::OpenFromValidationToken(token));
                if (object)
                {
                    return object;
                }
                else
                {
                    throw IncorrectTypeException();
                }
            }
        }
        else
        {
            if (createMode == CreateObjectMode::OpenOnly)
            {
                throw NotFoundException();
            }
            else if (!isDirectory)
            {
                throw NotADirectoryException();
            }
            else
            {
                Timer* newTimer = new Timer(time, flags);
                ObjectManager::Add(path, newTimer, token);
                return newTimer->MakeShared();
            }
        }
    }
}

///
/// \brief Decrement remaining time and wake up waiting threads.
///
/// \param time : Amount of time to decrement, in milliseconds.
///
/// \return true if the timer expired, false otherwise.
///
bool Timer::DecrementTime(long long time)
{
    m_remainingTime -= time;

    if (m_remainingTime < 0)
    {
        Scheduler::WakeThreads(MakeShared());
        return true;
    }
    else
    {
        return false;
    }
}

TimerRAII Timer::MakeShared()
{
    Reference();
    return std::shared_ptr<Timer>(this, std::mem_fn(&Timer::Close));
}