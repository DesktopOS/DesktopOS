/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Mutex object
*   Desktop Kernel Core Component
**********************************************************/
#include <exceptions.h>
#include <process.h>
#include <sync.h>
using namespace Kernel;


///
/// \brief Initialize the mutex.
///
/// \param flags    : Mutex initialization flags.
///
Mutex::Mutex(int flags)
    : Object(flags), m_owner(nullptr)
{
}

///
/// \brief Create or open an existing mutex.
///
/// Responsible for enforcing CreateObjectMode options, instantiating
/// mutexes, and placing them into the object namespace.
///
/// \param path         : Full path to mutex to open or create.
/// \param flags        : Flags to pass to the mutex constructor.
/// \param createMode   : Whether the object should be created and/or opened.
///
/// \throw AlreadyExistsException       : An object with the same name already
///                                       exists.
/// \throw IncorrectTypeException       : An object was found, but was not a
///                                       mutex.
/// \throw InvalidParameterException    : The createMode is not valid.
/// \throw NotADirectoryException       : The parent specified for the mutex is
///                                       not a directory.
/// \throw NotFoundException            : The mutex was not found.
///
/// \return RAII wrapper around the mutex.
///
MutexRAII Mutex::Create(const std::string& path,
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

        return (new Mutex(flags))->MakeShared();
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
                auto object = std::dynamic_pointer_cast<Mutex>(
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
                Mutex* newMutex = new Mutex(flags);
                ObjectManager::Add(path, newMutex, token);
                return newMutex->MakeShared();
            }
        }
    }
}

MutexRAII Mutex::MakeShared()
{
    Reference();
    return std::shared_ptr<Mutex>(this, std::mem_fn(&Mutex::Close));
}

///
/// \brief Release the mutex.
///
/// \throw InvalidOperationException    : The mutex is not owned by the calling
///                                       thread, or it was released more times
///                                       than it was acquired.
///
void Mutex::Release()
{
    bool wake = false;

    {
        DisabledInterruptsRegion dir;

        //
        // It is only valid to release a mutex if it is owned by the current
        // thread.
        //
        if (ProcessManager::CurrentThread == m_owner)
        {
            int count = --m_blockCount;

            if (!count)
            {
                //
                // If count is 0, this thread's last reference to the mutex has
                // been released, so wake up to one waiting thread.
                //
                m_owner->Close();
                m_owner = nullptr;
                wake = true;
            }
            else if (count < 0)
            {
                throw InvalidOperationException();
            }
        }
        else
        {
            throw InvalidOperationException();
        }
    }

    if (wake)
    {
        Reference();
        Scheduler::WakeThreads(MakeShared(), 1);
    }
}

///
/// \brief Set the owner of the mutex to an arbitrary thread.
///
/// \param thread   : Owner of mutex.
/// \param count    : Number of acquisitions by the owning thread.
///
void Mutex::SetOwner(ThreadRAII thread, int count)
{
    m_blockCount = count;
    m_owner = thread.get();
    m_owner->Reference();
}

///
/// \brief Acquire the mutex if it can be acquired immediately.
///
/// \return true if the mutex has been acquired, false otherwise.
///
bool Mutex::TryWait()
{
    DisabledInterruptsRegion dir;
    if (ProcessManager::CurrentThread == m_owner)
    {
        if (m_flags & Flags::NonReentrant)
        {
            throw ReentrancyException();
        }

        AtomicIncrement(m_blockCount);
        return true;
    }
    else if (m_owner)
    {
        return false;
    }
    else
    {
        m_owner = ProcessManager::CurrentThread;
        m_owner->Reference();
        m_blockCount = 1;
        return true;
    }
}

///
/// \brief Acquire the mutex.
///
void Mutex::Wait()
{
retry:
    bool wait = false;

    {
        DisabledInterruptsRegion dir;

        if (ProcessManager::CurrentThread == m_owner)
        {
            if (m_flags & Flags::NonReentrant)
            {
                throw ReentrancyException();
            }
            
            m_blockCount++;
        }
        else if (m_owner)
        {
            //
            // If the mutex is owned by a different thread, we need to wait for
            // the mutex outside of the disabled interrupts region.
            //
            wait = true;
        }
        else
        {
            m_owner = ProcessManager::CurrentThread;
            m_owner->Reference();
            m_blockCount = 1;
        }
    }

    if (wait)
    {
        Object::Wait();
        goto retry;
    }
}