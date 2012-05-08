/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Object methods
*   Desktop Kernel Core Component
**********************************************************/
#include <debug.h>
#include <io.h>
#include <kernel.h>
#include <list>
#include <object.h>
#include <process.h>
#include <runtime.h>
using namespace Kernel;
using namespace std;

///
/// \brief Initialize the object.
///
/// \param flags    : object initialization flags.
///
Object::Object(int flags = 0)
    : m_flags(0), m_queryHandler(nullptr), m_refCount(1)
{
    if (flags & CreateFlags::NotPersistent)
    {
        m_flags = Flags::Temporary;
    }

	if (flags & CreateFlags::Directory)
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
/// \brief Close a reference to the object.
///
/// If the reference count reaches zero and there is either a deletion in
/// progress, or the object is not persistent, then it will be removed from
/// the object namespace at that time. If this function is called when the
/// reference count is 0, then a kernel panic is initiated.
///
void Object::Close()
{
    if (m_refCount)
    {
        if ((--m_refCount == 0) &&
            ((m_flags & Flags::DeletionInProgress) || (m_flags & Flags::Temporary)))
        {
            /// \todo Remove object from object tree.
        }
    }
    else
    {
        Panic("Object closed when there are no outstanding references", this);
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
	m_flags |= Flags::DeletionInProgress;
}

///
/// \brief Get the name of the object.
///
/// \return Name of object.
std::string Object::GetName()
{
	return m_name;
}

///
/// \brief Return the size of the object.
///
/// This function should be overridden by any derived objects that have a
/// concept of size.
///
/// \return -1 to represent an object that does not support size.
///
fileoffset Object::GetSize()
{
	return -1;
}

///
/// \brief Get the type of an object.
///
/// \return Object::Type enumeration representing the object type.
///
ObjectType::Enum Object::GetType()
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
    else if (dynamic_cast<Link*>(this))
    {
        return ObjectType::Link;
    }
    else if (dynamic_cast<Mapping*>(this))
    {
        return ObjectType::Mapping;
    }
    else if (dynamic_cast<Process*>(this))
    {
        return ObjectType::Process;
    }
    else if (dynamic_cast<Semaphore*>(this))
    {
        return ObjectType::Semaphore;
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
fileoffset Object::Read(char* buffer, fileoffset length, fileoffset start)
{
    if (m_queryHandler)
    {
		return m_queryHandler->Query(this, QUERY_READ, buffer, length, start);
    }
    else
    {
	    return -1;
    }
}

///
/// \brief Increment the reference count of the object.
///
void Object::Reference()
{
    m_refCount++;
}

///
/// \brief Handle a redirected operation.
///
/// This function should be overridden by any derived objects that can handle
/// the query interface.
///
/// \return -1 to represent an object that does not support the query
///     interface.
///
fileoffset Object::Query(
    void* path,
    QueryType type,
    void* buffer,
    fileoffset length,
    fileoffset start)
{
	return -1;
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
fileoffset Object::Write(const char* buffer, fileoffset length, fileoffset start)
{
	if (m_queryHandler)
    {
		return m_queryHandler->Query(this, QUERY_WRITE, const_cast<char*>(buffer), length, start);
	}
	else
    {
		return -1;
	}
}
