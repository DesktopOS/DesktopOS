/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Object class
*   Muon Kernel Core Component
**********************************************************/
#include <MuonKernel.h>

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

Object::~Object()
{
}

void Object::Block()
{
    ++m_blockCount;
}

void Object::Close()
{
    int newRefCount = --m_refCount;
    if (!newRefCount && ((m_flags & Flags::DeletionInProgress) || (m_flags & Flags::Temporary)))
    {
        /// \todo Remove object from object tree.
    }
    else if (newRefCount < 0)
    {
        Kernel::Panic("Object closed when there are no outstanding references");
    }
}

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

long long Object::GetSize()
{
    return -1;
}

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

bool Object::IsDirectory()
{
    return (m_flags & Flags::Directory);
}

ObjectRAII Object::MakeShared()
{
    Reference();
    return std::shared_ptr<Object>(this, std::mem_fn(&Object::Close));
}

ObjectRAII Object::Open(const std::string& path)
{
    Lock lock(ObjectManager::GlobalLock);
    bool alreadyExists, isDirectory;
    auto token = ObjectManager::ValidatePath(path, &alreadyExists, &isDirectory);

    if (!alreadyExists)
    {
        throw NotFoundException();
    }
    
    return ObjectManager::OpenFromValidationToken(token);
}

long long Object::Query(void* path,
                        QueryType type,
                        void* buffer,
                        long long length,
                        long long start)
{
    throw NotImplementedException();
}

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

void Object::SetQueryHandler(ObjectRAII handler)
{
    m_queryHandler = handler;
}

void Object::Reference()
{
    ++m_refCount;
}

void Object::Signal()
{
    if (--m_blockCount <= 0)
    {
        Scheduler::WakeThreads(MakeShared());
    }
}

bool Object::TryWait()
{
    return m_blockCount <= 0;
}

void Object::Wait()
{
    /// \todo Race condition: object is signalled after conditional but before going to waitlist.
    if (m_blockCount > 0)
    {
        Reference();
        ProcessManager::CurrentThread->StartWait(MakeShared());
    }
}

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