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


Object::Object(const std::string &path, CreateFlags flags)
    : m_flags(0), m_refCount(0), m_signalled(true)
{
    if (IsSet(flags, CreateFlags::Persistent))
    {
        m_flags |= InternalFlags::Persistent;
    }

    if (IsSet(flags, CreateFlags::Directory))
    {
        m_flags |= InternalFlags::Directory;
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
    auto thread = CurrentPcb()->CurrentThread;
    thread->Reference();

    {
        Lock::Region lock(m_lock);
        m_waiters.push_back(thread);
    }

    Reference();
    thread->StartWait(this);
}


void Object::Close()
{
    int newRefCount = --m_refCount;
    if (!newRefCount &&
        ((m_flags & InternalFlags::DeletionInProgress) || !(m_flags & InternalFlags::Persistent)))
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


ObjectRef Object::Create(const std::string &path, CreateFlags flags)
{
    if (IsSet(flags, CreateFlags::CreateOnly | CreateFlags::OpenOnly))
    {
        throw InvalidParameterException();
    }

    if (path.empty())
    {
        if (IsSet(flags, CreateFlags::OpenOnly))
        {
            throw InvalidParameterException();
        }

        return (new Object(path, flags))->MakeShared();
    }

    if (IsSet(flags, CreateFlags::CreateOnly))
    {
        return (new Object(path, flags))->MakeShared();
    }
    else if (IsSet(flags, CreateFlags::OpenOnly))
    {
        return Open(path);
    }
    else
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
}


void Object::Delete()
{
    m_flags |= InternalFlags::DeletionInProgress;
}


size_t Object::GetAttribute(const std::string &name, void *buffer, size_t length)
{
    throw NotFoundException();
}


std::vector<std::string> Object::GetAttributeList()
{
    std::vector<std::string> list;
    return GetAttributeList(list);
}


std::vector<std::string> &Object::GetAttributeList(std::vector<std::string> &list)
{
    return list;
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
    return 0;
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
    return (m_flags & InternalFlags::Directory);
}


ObjectRef Object::Open(const std::string &path)
{
    if (path[0] != '/')
    {
        throw InvalidParameterException();
    }

    return InternalOpen(path);
}


std::pair<Object::AttributeNamespace, std::string> Object::ParseAttributeName(
    const std::string &name)
{
    std::pair<AttributeNamespace, std::string> ret;

    if (name.substr(0, 7) == "Device.")
    {
        ret.first = AttributeNamespace::Device;
    }
    else if (name.substr(0, 7) == "System.")
    {
        ret.first = AttributeNamespace::System;
    }
    else if (name.substr(0, 5) == "User.")
    {
        ret.first = AttributeNamespace::User;
    }
    else
    {
        throw InvalidParameterException();
    }

    auto separator = name.find_first_of('.');
    if ((separator == std::string::npos) || (separator != name.find_last_of('.')))
    {
        throw InvalidParameterException();
    }

    ret.second = name.substr(separator + 1);
    if (ret.second.empty())
    {
        throw InvalidParameterException();
    }

    return ret;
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
    m_signalled = true;
    WakeAll();
}


bool Object::TryWait()
{
    return m_signalled;
}


void Object::Unsignal()
{
    m_signalled = false;
}


void Object::Wait()
{
    if (!m_signalled)
    {
        Block();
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


void Object::Wake(unsigned count)
{
    Thread *thread;
    while (count)
    {
        m_lock.Acquire();
        if (m_waiters.size())
        {
            thread = m_waiters.front();
            m_waiters.pop_front();
            m_lock.Release();

            --count;
            thread->EndWait(this);
            Close();
        }
        else
        {
            //
            // If there are still waiters to be released, then to avoid a race condition between
            // blocking and waking, the loop must be retried. Release and reacquire the spinlock
            // in order to make forward progress.
            //
            m_lock.Release();
            _mm_pause();
            continue;
        }
    }
}


void Object::WakeAll()
{
    m_lock.Acquire();
    while (m_waiters.size())
    {
        auto thread = m_waiters.front();
        m_waiters.pop_front();
        m_lock.Release();

        thread->EndWait(this);
        Close();
        m_lock.Acquire();
    }
    m_lock.Release();
}


uint64_t Object::Write(const void *buffer, uint64_t length, uint64_t start)
{
    throw NotImplementedException();
}
}
