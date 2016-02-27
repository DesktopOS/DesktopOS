/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Object class
*   Muon Kernel Core Component
**********************************************************/
#include <private/object.h>

namespace Muon::Kernel {


Object::Object(unsigned flags)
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


void Object::AddToNamespace(const std::string &path, Object *object, ObjectContainer *container)
{
    std::string name = path.substr(path.rfind('/') + 1);

    auto newContainer = new ObjectContainer();
    newContainer->Object = object;
    newContainer->Name = name;
    newContainer->Parent = container;

    container->Children[name] = newContainer;
    object->m_container = newContainer;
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
        Panic("Object closed when there are no outstanding references");
    }
}


ObjectRef Object::Create(const std::string &path, unsigned flags, CreateObjectMode createMode)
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
        Lock::Region lock(NamespaceLock);
        bool alreadyExists;
        bool isDirectory;
        auto container = ValidatePath(path, &alreadyExists, &isDirectory);

        if (alreadyExists)
        {
            if (createMode == CreateObjectMode::CreateOnly)
            {
                throw AlreadyExistsException();
            }
            else
            {
                return OpenFromContainer(container);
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
                AddToNamespace(path, newObject, container);
                return newObject->MakeShared();
            }
        }
    }
}


void Object::Delete()
{
    m_flags |= Flags::DeletionInProgress;
}


template<> int64_t Object::GetAttribute<int64_t>(const std::string &name)
{
    Lock::Region lock(m_lock);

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


template<> std::string Object::GetAttribute<std::string>(const std::string &name)
{
    Lock::Region lock(m_lock);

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
    Lock::Region lock(NamespaceLock);
    std::string path;

    for (auto container = m_container;
         container && container->Parent;
         container = container->Parent)
    {
        path = "/" + container->Name + path;
    }

    return path;
}


uint64_t Object::GetSize()
{
    return 0;
}


ObjectType Object::GetType()
{
    /*if (dynamic_cast<Device*>(this))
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
    else*/
    {
        return ObjectType::Object;
    }
}


bool Object::IsDirectory()
{
    return (m_flags & Flags::Directory);
}


ObjectRef Object::MakeShared()
{
    Reference();
    return std::shared_ptr<Object>(this, std::mem_fn(&Object::Close));
}


ObjectRef Object::Open(const std::string &path)
{
    Lock::Region lock(NamespaceLock);
    bool alreadyExists;
    bool isDirectory;
    auto container = ValidatePath(path, &alreadyExists, &isDirectory);

    if (!alreadyExists)
    {
        throw NotFoundException();
    }
    
    return OpenFromContainer(container);
}


ObjectRef Object::OpenFromContainer(ObjectContainer *container)
{
    return container->Object->MakeShared();
}


uint64_t Object::Query(void *path, QueryType type, void *buffer, uint64_t length, uint64_t start)
{
    throw NotImplementedException();
}


uint64_t Object::Read(char *buffer, uint64_t length, uint64_t start)
{
    if (!m_queryHandler)
    {
        throw NotImplementedException();
    }

    return m_queryHandler->Query(this, QueryType::Read, buffer, length, start);
}


void Object::SetAttribute(const std::string &name, int64_t value)
{
    Lock::Region lock(m_lock);
    m_intAttributes[name] = value;
    m_stringAttributes.erase(name);
}


void Object::SetAttribute(const std::string &name, const std::string &value)
{
    Lock::Region lock(m_lock);
    m_stringAttributes[name] = value;
    m_intAttributes.erase(name);
}


void Object::SetQueryHandler(ObjectRef handler)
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
        //Scheduler::WakeThreads(MakeShared());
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
        //ProcessManager::CurrentThread->StartWait(MakeShared());
    }
}


bool Object::WaitTimeout(int64_t time)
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


uint64_t Object::Write(const char *buffer, uint64_t length, uint64_t start)
{
    if (!m_queryHandler)
    {
        throw NotImplementedException();
    }

    return m_queryHandler->Query(this, QueryType::Write, const_cast<char *>(buffer), length, start);
}
}
