/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Device manager
*   Desktop Kernel Core Component
**********************************************************/
#include <exceptions.h>
#include <io.h>
using namespace Kernel;


///
/// \brief Initialize the device object.
///
/// \param name     : name of the object (not path).
/// \param flags    : object initialization flags.
/// \param driver   : driver used by the device.
///
Device::Device(Driver* driver, int flags)
    : Object(flags), m_context(nullptr), m_driver(driver)
{
    driver->Reference();
    m_stack.push_front(this);
    
    if (driver->m_addDevice)
    {
        m_context = driver->m_addDevice(this);
    }
}

void* Device::Control(unsigned operation, long long value, void* buffer)
{
    IoRequest ioreq;
    ioreq.DeviceIterator = m_stack.begin();
    ioreq.PrimaryDevice = this;

    while (ioreq.DeviceIterator != ioreq.PrimaryDevice->m_stack.end())
    {
        Device* current = *ioreq.DeviceIterator;

        if (current->m_driver->m_control)
        {
            ioreq.CurrentDevice = current;
            ioreq.Context = current->m_context;
            return current->m_driver->m_control(&ioreq, operation, value, buffer);
        }

        ++ioreq.DeviceIterator;
    }

    throw NotImplementedException();
}

DeviceRAII Device::Create(const std::string& path, Driver* driver, int flags)
{
    if (path.empty() || !driver)
    {
        throw InvalidParameterException();
    }

    Lock lock(ObjectManager::GlobalLock);
    bool alreadyExists, isDirectory;
    auto token = ObjectManager::ValidatePath(path, &alreadyExists, &isDirectory);

    if (alreadyExists)
    {
        throw AlreadyExistsException();
    }
    else if (!isDirectory)
    {
        throw NotADirectoryException();
    }
    else
    {
        Device* newDevice = new Device(driver, flags);
        ObjectManager::Add(path, newDevice, token);
        return MAKE_DEVICE_RAII(newDevice);
    }
}

long long Device::Query(void* object, QueryType type, void* buffer, long long length, long long start)
{
    IoRequest ioreq;
    ioreq.DeviceIterator = m_stack.begin();
    ioreq.PrimaryDevice = this;

    while (ioreq.DeviceIterator != ioreq.PrimaryDevice->m_stack.end())
    {
        Device* current = *ioreq.DeviceIterator;
        if (current->m_driver->m_query)
        {
            ioreq.CurrentDevice = current;
            ioreq.Context = current->m_context;
            return current->m_driver->m_query(&ioreq, object, type, buffer, length, start);
        }

        ++ioreq.DeviceIterator;
    }

    throw NotImplementedException();
}

long long Device::Read(char* buffer, long long length, long long start)
{
    IoRequest ioreq;
    ioreq.DeviceIterator = m_stack.begin();
    ioreq.PrimaryDevice = this;

    while (ioreq.DeviceIterator != ioreq.PrimaryDevice->m_stack.end())
    {
        Device* current = *ioreq.DeviceIterator;

        if (current->m_driver->m_read)
        {
            ioreq.CurrentDevice = current;
            ioreq.Context = current->m_context;
            return current->m_driver->m_read(&ioreq, buffer, length, start);
        }

        ++ioreq.DeviceIterator;
    }

    throw NotImplementedException();
}

long long Device::Write(const char* buffer, long long length, long long start)
{
    IoRequest ioreq;
    ioreq.DeviceIterator = m_stack.begin();
    ioreq.PrimaryDevice = this;

    while (ioreq.DeviceIterator != ioreq.PrimaryDevice->m_stack.end())
    {
        Device* current = *ioreq.DeviceIterator;

        if (current->m_driver->m_write)
        {
            ioreq.CurrentDevice = current;
            ioreq.Context = current->m_context;
            return current->m_driver->m_write(&ioreq, buffer, length, start);
        }

        ++ioreq.DeviceIterator;
    }

    throw NotImplementedException();
}