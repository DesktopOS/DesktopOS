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
/// \param count    : Mutex count.
/// \param flags    : Mutex initialization flags.
///
Mutex::Mutex(int flags)
    : Object(flags), m_count(0)
{
}

///
/// \brief Create or open an existing mutex.
///
/// Responsible for enforcing CreateObjectMode options, instantiating
/// mutexes, and placing them into the object namespace.
///
/// \param path         : Full path to mutex to open or create.
/// \param count        : Mutex count.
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

        return MAKE_MUTEX_RAII(new Mutex(flags));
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
                return MAKE_MUTEX_RAII(newMutex);
            }
        }
    }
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
    //
    // It is only valid to release a mutex if it is owned by the current
    // thread.
    //
    if (ProcessManager::CurrentThread == m_owner.get())
    {
        int count = AtomicDecrement(m_count);

        if (!count)
        {
            //
            // If count is 0, this thread's last reference to the mutex has
            // been released, so wake up to one waiting thread.
            //
            Reference();
            Scheduler::WakeThreads(MAKE_OBJECT_RAII(this), 1);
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

///
/// \brief Set the owner of the mutex to an arbitrary thread.
///
/// \param thread   : Owner of mutex.
/// \param count    : Number of acquisitions by the owning thread.
///
void Mutex::SetOwner(ThreadRAII thread, int count)
{
    m_count = count;
    m_owner = thread;
}

///
/// \brief Acquire the mutex if it can be acquired immediately.
///
/// \return true if the mutex has been acquired, false otherwise.
///
bool Mutex::TryWait()
{
    DisabledInterruptsRegion dir;
    if (ProcessManager::CurrentThread == m_owner.get())
    {
        AtomicIncrement(m_count);
        return true;
    }
    else if (m_owner)
    {
        return false;
    }
    else
    {
        ProcessManager::CurrentThread->Reference();
        m_owner = MAKE_THREAD_RAII(ProcessManager::CurrentThread);
        m_count = 1;
        return true;
    }
}

///
/// \brief Acquire the mutex.
///
void Mutex::Wait()
{
    bool wait = false;

    {
        DisabledInterruptsRegion dir;
        if (ProcessManager::CurrentThread == m_owner.get())
        {
            AtomicIncrement(m_count);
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
            ProcessManager::CurrentThread->Reference();
            m_owner = MAKE_THREAD_RAII(ProcessManager::CurrentThread);
            m_count = 1;
        }
    }

    if (wait)
    {
        Object::Wait();
    }
}