/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Event object
*   Desktop Kernel Core Component
**********************************************************/
#include <exceptions.h>
#include <process.h>
#include <sync.h>
using namespace Kernel;


///
/// \brief Initialize the event.
///
/// \param flags    : Event initialization flags.
///
Event::Event(int flags)
    : Object(flags)
{
    // Set the initial state of the event to non-signalled.
    Block();
}

///
/// \brief Create or open an existing event.
///
/// Responsible for enforcing CreateObjectMode options, instantiating events,
/// and placing them into the object namespace.
///
/// \param path         : Full path to event to open or create.
/// \param flags        : Flags to pass to the event constructor.
/// \param createMode   : Whether the event should be created and/or opened.
///
/// \throw AlreadyExistsException       : An object with the same name already
///                                       exists.
/// \throw IncorrectTypeException       : An object was found, but was not an
///                                       event.
/// \throw InvalidParameterException    : The createMode is not valid.
/// \throw NotADirectoryException       : The parent specified for the event is
///                                       not a directory.
/// \throw NotFoundException            : The event was not found.
///
/// \return RAII wrapper around the event.
///
EventRAII Event::Create(const std::string& path, int flags, CreateObjectMode createMode)
{
    if (path.empty())
	{
		if ((createMode != CreateObjectMode::CreateOnly) &&
            (createMode != CreateObjectMode::OpenOrCreate))
		{
			throw InvalidParameterException();
		}

        return (new Event(flags))->MakeShared();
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
                auto object = std::dynamic_pointer_cast<Event>(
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
                Event* newEvent = new Event(flags);
                ObjectManager::Add(path, newEvent, token);
                return newEvent->MakeShared();
            }
        }
    }
}

///
/// \brief Get event status.
///
/// \return true if signalled, false if not.
///
bool Event::GetStatus()
{
    return m_blockCount <= 0;
}

EventRAII Event::MakeShared()
{
    Reference();
    return std::shared_ptr<Event>(this, std::mem_fn(&Event::Close));
}

///
/// \brief Wake up to one waiting thread.
///
void Event::Pulse()
{
    Reference();
    Scheduler::WakeThreads(MakeShared(), 1);
}

///
/// \brief Set event status.
///
/// \param status   : true if event should be signalled, false otherwise.
///
void Event::SetStatus(bool signalled)
{
    if (signalled && (m_blockCount > 0))
    {
        Signal();
    }
    else if (!signalled && (m_blockCount <= 0))
    {
        m_blockCount = 1;
    }
}