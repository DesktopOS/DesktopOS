/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Object class
*   Desktop Kernel Core Component
**********************************************************/
#include <exceptions.h>
#include <io.h>
#include <object.h>
#include <process.h>
#include <sync.h>
using namespace Kernel;


Object::Object(int flags)
    : m_blockCount(0), m_flags(0), m_container(nullptr), m_queryHandler(nullptr), m_refCount(0)
{
    if (flags & CreateObjectFlags::NotPersistent)
    {
        m_flags = Flags::Temporary;
    }

    if (flags & CreateObjectFlags::Directory)
    {
        m_flags = Flags::Directory;
    }
}

///
/// \brief Virtual destructor to enable derived objects to clean up.
///
Object::~Object()
{
}

///
/// \brief Put the object into a blocked/non-signalled state.
///
void Object::Block()
{
    AtomicIncrement(m_blockCount);
}

///
/// \brief Close a reference to the object.
///
/// If the reference count reaches zero and there is either a deletion in
/// progress, or the object is not persistent, then it will be removed from
/// the object namespace at that time. If this function is called when the
/// reference count is 0, then a kernel panic is initiated.
///
void Object::Close()
{
    int newRefCount = AtomicDecrement(m_refCount);
    if (!newRefCount && ((m_flags & Flags::DeletionInProgress) || (m_flags & Flags::Temporary)))
    {
        /// \todo Remove object from object tree.
    }
    else if (newRefCount < 0)
    {
        Panic("Object closed when there are no outstanding references");
    }
}

///
/// \brief Create or open an existing object.
///
/// Responsible for enforcing CreateObjectMode options, instantiating objects,
/// and placing them into the object namespace.
///
/// \param path         : Full path to object to open or create.
/// \param flags        : Flags to pass to the object constructor.
/// \param createMode   : Whether the object should be created and/or opened.
///
/// \throw AlreadyExistsException       : An object with the same name already
///                                       exists.
/// \throw InvalidParameterException    : The createMode is not valid.
/// \throw NotADirectoryException       : The parent specified for the object
///                                       is not a directory.
/// \throw NotFoundException            : The object was not found.
///
/// \return RAII wrapper around the object.
///
ObjectRAII Object::Create(const std::string& path, int flags, CreateObjectMode createMode)
{
    if (path.empty())
	{
		if ((createMode != CreateObjectMode::CreateOnly) &&
            (createMode != CreateObjectMode::OpenOrCreate))
		{
			throw InvalidParameterException();
		}

        return (new Object(flags))->MakeShared();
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
                return ObjectManager::OpenFromValidationToken(token);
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
                Object* newObject = new Object(flags);
                ObjectManager::Add(path, newObject, token);
                return newObject->MakeShared();
            }
        }
    }
}

///
/// \brief Initiate a deletion of the object.
///
/// The object is not actually deleted until all outstanding references to it
/// are closed.
///
void Object::Delete()
{
    Lock lock(m_lock);
    m_flags |= Flags::DeletionInProgress;
}

template<> long long Object::GetAttribute<long long>(const std::string& name)
{
    Lock lock(m_lock);

    try
    {
        return m_intAttributes.at(name);
    }
    catch (std::out_of_range)
    {
        if (m_stringAttributes.count(name))
        {
            throw IncorrectTypeException();
        }
        else
        {
            throw NotFoundException();
        }
    }
}

template<> std::string Object::GetAttribute<std::string>(const std::string& name)
{
    Lock lock(m_lock);

    try
    {
        return m_stringAttributes.at(name);
    }
    catch (std::out_of_range)
    {
        if (m_intAttributes.count(name))
        {
            throw IncorrectTypeException();
        }
        else
        {
            throw NotFoundException();
        }
    }
}

std::string Object::GetPath()
{
    return ObjectManager::GetPath(this);
}

///
/// \brief Return the size of the object.
///
/// This function should be overridden by any derived objects that have a
/// concept of size.
///
/// \return -1 to represent an object that does not support size.
///
long long Object::GetSize()
{
    return -1;
}

///
/// \brief Get the type of an object.
///
/// \return ObjectType enumeration representing the object type.
///
ObjectType Object::GetType()
{
    if (dynamic_cast<Device*>(this))
    {
        return ObjectType::Device;
    }
    else if (dynamic_cast<Driver*>(this))
    {
        return ObjectType::Driver;
    }
    else if (dynamic_cast<Event*>(this))
    {
        return ObjectType::Event;
    }
    else if (dynamic_cast<Process*>(this))
    {
        return ObjectType::Process;
    }
    else if (dynamic_cast<Thread*>(this))
    {
        return ObjectType::Thread;
    }
    else if (dynamic_cast<Timer*>(this))
    {
        return ObjectType::Timer;
    }
    else
    {
        return ObjectType::Object;
    }
}

///
/// \brief Determines whether the object is a directory.
///
/// \return true if the object is a directory, false if not.
///
bool Object::IsDirectory()
{
    return (m_flags & Flags::Directory);
}

ObjectRAII Object::MakeShared()
{
    Reference();
    return std::shared_ptr<Object>(this, std::mem_fn(&Object::Close));
}

long long Object::Query(void* path,
                        QueryType type,
                        void* buffer,
                        long long length,
                        long long start)
{
    throw NotImplementedException();
}

///
/// \brief Reads data from an object.
///
/// If a query handler has been registered for this object, it will be invoked
/// to perform the operation.
///
/// \return -1 to represent an object that does not support reading data, or
///     the result of the Query function if this object has a registered query
///     handler.
///
long long Object::Read(char* buffer, long long length, long long start)
{
    if (m_queryHandler)
    {
        return m_queryHandler->Query(this, QueryType::Read, buffer, length, start);
    }
    else
    {
        return -1;
    }
}

void Object::SetAttribute(const std::string& name, long long value)
{
    Lock lock(m_lock);
    m_intAttributes[name] = value;
    m_stringAttributes.erase(name);
}

void Object::SetAttribute(const std::string& name, const std::string& value)
{
    Lock lock(m_lock);
    m_stringAttributes[name] = value;
    m_intAttributes.erase(name);
}

///
/// \brief Increment the reference count of the object.
///
void Object::Reference()
{
    AtomicIncrement(m_refCount);
}

///
/// \brief Signal the object, potentially releasing threads from a wait state.
///
void Object::Signal()
{
    if (AtomicDecrement(m_blockCount) <= 0)
    {
        Scheduler::WakeThreads(MakeShared());
    }
}

///
/// \brief See if the object is signalled, but do not wait.
///
/// \return true if the object is signalled, false otherwise.
///
bool Object::TryWait()
{
    return m_blockCount <= 0;
}

///
/// \brief Wait for the object to become signalled/unblocked.
///
void Object::Wait()
{
    /// \todo Race condition: object is signalled after conditional but before going to waitlist.
    if (m_blockCount > 0)
    {
        Reference();
        ProcessManager::CurrentThread->StartWait(MakeShared());
    }
}

///
/// \brief Wait for the object to be signalled or for the timeout to expire.
///
/// \param time : Maximum time to wait, in milliseconds.
///
/// \throw NotImplementedException  : Always thrown.
///
/// \return true if the object was signalled, false if the timeout expired.
///
bool Object::WaitTimeout(long long time)
{
    if (time > 0)
    {
        throw NotImplementedException();
    }
    else
    {
        return TryWait();
    }
}

///
/// \brief Writes data to an object.
///
/// If a query handler has been registered for this object, it will be invoked
/// to perform the operation.
///
/// \return -1 to represent an object that does not support writing data, or
///     the result of the Query function if this object has a registered query
///     handler.
///
long long Object::Write(const char* buffer, long long length, long long start)
{
    if (m_queryHandler)
    {
        return m_queryHandler->Query(this, QueryType::Write, const_cast<char*>(buffer), length, start);
    }
    else
    {
        return -1;
    }
}