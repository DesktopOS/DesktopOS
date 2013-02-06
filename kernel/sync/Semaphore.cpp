/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Semaphore object
*   Desktop Kernel Core Component
**********************************************************/
#include <exceptions.h>
#include <process.h>
#include <sync.h>
using namespace Kernel;


///
/// \brief Initialize the semaphore.
///
/// \param count    : Semaphore count.
/// \param flags    : Semaphore initialization flags.
///
Semaphore::Semaphore(int count, int flags)
    : Object(flags)
{
    m_blockCount = -count;
}

///
/// \brief Create or open an existing semaphore.
///
/// Responsible for enforcing CreateObjectMode options, instantiating
/// semaphores, and placing them into the object namespace.
///
/// \param path         : Full path to semaphore to open or create.
/// \param count        : Semaphore count.
/// \param flags        : Flags to pass to the semaphore constructor.
/// \param createMode   : Whether the object should be created and/or opened.
///
/// \throw AlreadyExistsException       : An object with the same name already
///                                       exists.
/// \throw IncorrectTypeException       : An object was found, but was not a
///                                       semaphore.
/// \throw InvalidParameterException    : The createMode is not valid.
/// \throw NotADirectoryException       : The parent specified for the
///                                       semaphore is not a directory.
/// \throw NotFoundException            : The semaphore was not found.
///
/// \return RAII wrapper around the semaphore.
///
SemaphoreRAII Semaphore::Create(const std::string& path,
                                int count,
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

        return (new Semaphore(count, flags))->MakeShared();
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
                auto object = std::dynamic_pointer_cast<Semaphore>(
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
                Semaphore* newSemaphore = new Semaphore(count, flags);
                ObjectManager::Add(path, newSemaphore, token);
                return newSemaphore->MakeShared();
            }
        }
    }
}

SemaphoreRAII Semaphore::MakeShared()
{
    Reference();
    return std::shared_ptr<Semaphore>(this, std::mem_fn(&Semaphore::Close));
}

///
/// \brief Release the semaphore.
///
void Semaphore::Release()
{
    if (AtomicDecrement(m_blockCount) < 0)
    {
        Reference();
        Scheduler::WakeThreads(MakeShared(), 1);
    }
}

///
/// \brief Acquire the semaphore if it can be acquired immediately.
///
/// \return true if the semaphore has been acquired, false otherwise.
///
bool Semaphore::TryWait()
{
    AtomicIncrement(m_blockCount);
    bool result = Object::TryWait();

    if (result)
    {
        return true;
    }
    else
    {
        AtomicDecrement(m_blockCount);
        return false;
    }
}

///
/// \brief Acquire the semaphore.
///
void Semaphore::Wait()
{
    AtomicIncrement(m_blockCount);
    Object::Wait();
}