/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Object class
*   Muon Kernel Core Component
**********************************************************/
#include <private/object.h>

namespace Muon::Kernel {


Object::Object(int _flags)
    : blockCount(0), flags(0), container(nullptr), queryHandler(nullptr), refCount(0)
{
    if (_flags & CreateObjectFlags::NotPersistent)
    {
        flags = Flags::Temporary;
    }

    if (_flags & CreateObjectFlags::Directory)
    {
        flags = Flags::Directory;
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
    object->container = newContainer;
}


void Object::Block()
{
    ++blockCount;
}


void Object::Close()
{
    int newRefCount = --refCount;
    if (!newRefCount && ((flags & Flags::DeletionInProgress) || (flags & Flags::Temporary)))
    {
        /// \todo Remove object from object tree.
    }
    else if (newRefCount < 0)
    {
        Panic("Object closed when there are no outstanding references");
    }
}


ObjectRef Object::Create(const std::string &path, int flags, CreateObjectMode createMode)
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
        Lock::Region lr(NamespaceLock);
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
    flags |= Flags::DeletionInProgress;
}


template<> long long Object::GetAttribute<long long>(const std::string &name)
{
    Lock::Region lr(lock);

    try
    {
        return intAttributes.at(name);
    }
    catch (std::out_of_range)
    {
        if (stringAttributes.count(name))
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
    Lock::Region lr(lock);

    try
    {
        return stringAttributes.at(name);
    }
    catch (std::out_of_range)
    {
        if (intAttributes.count(name))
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
    Lock::Region lr(NamespaceLock);
    std::string path;

    for (auto c = container; c && c->Parent; c = c->Parent)
    {
        path = "/" + c->Name + path;
    }

    return path;
}


long long Object::GetSize()
{
    return -1;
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
    return (flags & Flags::Directory);
}


ObjectRef Object::MakeShared()
{
    Reference();
    return std::shared_ptr<Object>(this, std::mem_fn(&Object::Close));
}


ObjectRef Object::Open(const std::string &path)
{
    Lock::Region lr(NamespaceLock);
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


long long Object::Query(void *path,
                        QueryType type,
                        void *buffer,
                        long long length,
                        long long start)
{
    throw NotImplementedException();
}


long long Object::Read(char *buffer, long long length, long long start)
{
    if (queryHandler)
    {
        return queryHandler->Query(this, QueryType::Read, buffer, length, start);
    }
    else
    {
        return -1;
    }
}


void Object::SetAttribute(const std::string &name, long long value)
{
    Lock::Region lr(lock);
    intAttributes[name] = value;
    stringAttributes.erase(name);
}


void Object::SetAttribute(const std::string &name, const std::string& value)
{
    Lock::Region lr(lock);
    stringAttributes[name] = value;
    intAttributes.erase(name);
}


void Object::SetQueryHandler(ObjectRef handler)
{
    queryHandler = handler;
}


void Object::Reference()
{
    ++refCount;
}


void Object::Signal()
{
    if (--blockCount <= 0)
    {
        //Scheduler::WakeThreads(MakeShared());
    }
}


bool Object::TryWait()
{
    return blockCount <= 0;
}


void Object::Wait()
{
    /// \todo Race condition: object is signalled after conditional but before going to waitlist.
    if (blockCount > 0)
    {
        Reference();
        //ProcessManager::CurrentThread->StartWait(MakeShared());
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


long long Object::Write(const char *buffer, long long length, long long start)
{
    if (queryHandler)
    {
        return queryHandler->Query(this, QueryType::Write, const_cast<char *>(buffer), length, start);
    }
    else
    {
        return -1;
    }
}
}
