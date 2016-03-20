/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Object class
*   Muon Kernel Core Component
**********************************************************/
#include <private/object.h>

namespace Muon::Kernel {

ObjectRef Root;


Object::Object(const std::string &path, unsigned flags)
    : m_blockCount(0), m_flags(0), m_refCount(0)
{
    if (flags & CreateObjectFlags::Persistent)
    {
        m_flags |= Flags::Persistent;
    }

    if (flags & CreateObjectFlags::Directory)
    {
        m_flags |= Flags::Directory;
    }

    if (!path.empty())
    {
        if (path[0] != '/')
        {
            throw InvalidParameterException();
        }

        m_name = path.substr(path.find_last_of('/') + 1);
        m_parent = InternalOpen(path.substr(0, path.find_last_of('/')));
        m_parent->AddChild(this);
    }
}


Object::~Object()
{
}


void Object::AddChild(Object *object)
{
    if (!IsDirectory())
    {
        throw NotADirectoryException();
    }

    Lock::Region lock(m_lock);

    if (m_children.count(object->m_name))
    {
        throw AlreadyExistsException();
    }

    m_children[object->m_name] = object;
}


void Object::Block()
{
    ++m_blockCount;
}


void Object::Close()
{
    int newRefCount = --m_refCount;
    if (!newRefCount && ((m_flags & Flags::DeletionInProgress) || !(m_flags & Flags::Persistent)))
    {
        if (!m_name.empty())
        {
            m_parent->RemoveChild(this);
        }

        delete this;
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

        return (new Object(path, flags))->MakeShared();
    }

    if (createMode == CreateObjectMode::CreateOnly)
    {
        return (new Object(path, flags))->MakeShared();
    }
    else if (createMode == CreateObjectMode::OpenOnly)
    {
        return Open(path);
    }
    else if (createMode == CreateObjectMode::OpenOrCreate)
    {
        try
        {
            return Open(path);
        }
        catch (NotFoundException)
        {
            return (new Object(path, flags))->MakeShared();
        }
    }
    else
    {
        throw InvalidParameterException();
    }
}


void Object::Delete()
{
    m_flags |= Flags::DeletionInProgress;
}


const std::string &Object::GetName() const
{
    return m_name;
}


std::string Object::GetPath() const
{
    std::string path = "/" + m_name;

    for (auto parent = m_parent; parent && parent->m_parent; parent = parent->m_parent)
    {
        path = "/" + parent->m_name + path;
    }

    return path;
}


uint64_t Object::GetSize() const
{
    throw NotImplementedException();
}


ObjectType Object::GetType() const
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


ObjectRef Object::InternalOpen(const std::string &path)
{
    if (path.empty())
    {
        return Root;
    }

    Object *object = Root.get();
    size_t position = 1;
    for (;;)
    {
        size_t nextPosition = path.find('/', position);
        if (nextPosition == std::string::npos)
        {
            break;
        }
        else if ((nextPosition - position) == 0)
        {
            throw InvalidParameterException();
        }

        std::string component = path.substr(position, nextPosition - position);
        if (!object->m_children.count(component))
        {
            throw NotFoundException();
        }

        object = object->m_children[component];
        position = nextPosition + 1;
    }

    std::string name = path.substr(position);
    if (name.empty())
    {
        throw InvalidParameterException();
    }

    if (!object->m_children.count(name))
    {
        throw NotFoundException();
    }

    return object->m_children[name]->MakeShared();
}


void intrusive_ptr_add_ref(Object *object)
{
    object->Reference();
}


void intrusive_ptr_release(Object *object)
{
    object->Close();
}


bool Object::IsDirectory() const
{
    return (m_flags & Flags::Directory);
}


ObjectRef Object::Open(const std::string &path)
{
    if (path[0] != '/')
    {
        throw InvalidParameterException();
    }

    return InternalOpen(path);
}


uint64_t Object::Read(void *buffer, uint64_t length, uint64_t start)
{
    throw NotImplementedException();
}


void Object::Reference()
{
    ++m_refCount;
}


void Object::RemoveChild(Object *object)
{
    Lock::Region lock(m_lock);
    m_children.erase(object->m_name);
}


void Object::SetAttribute(const std::string &name,
                          const void *buffer,
                          size_t length,
                          AttributeFlags flags)
{
    throw NotImplementedException();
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


uint64_t Object::Write(const void *buffer, uint64_t length, uint64_t start)
{
    throw NotImplementedException();
}
}
