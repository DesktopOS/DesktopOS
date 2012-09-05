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
/// \brief Initialize a device object.
///
/// \param driver   : Driver used by the device.
/// \param flags    : Object initialization flags.
///
Device::Device(Driver* driver, int flags)
    : Object(flags), m_context(nullptr), m_driver(driver)
{
    driver->Reference();
    m_stack.push_front(MAKE_DEVICE_RAII(this));
    
    // If the driver provides an AddDevice routine, call it.
    if (driver->m_addDevice)
    {
        m_context = driver->m_addDevice(this);
    }
}

///
/// \brief Attach a device to the device stack.
///
/// \param device   : Device to attach.
/// \param position : Where to attach the device in the stack.
///
/// \throw InvalidParameterException    : An invalid position was specified.
///
void Device::Attach(DeviceRAII device, Position position)
{
    switch (position)
    {
    case Position::Bottom:
        m_stack.push_back(device);
        break;
    case Position::Top:
        m_stack.push_front(device);
        break;
    default:
        throw InvalidParameterException();
    }
}

///
/// \brief Device control interface.
///
/// \param operation    : Driver-specific operation to perform.
/// \param value        : Driver-specific value.
/// \param buffer       : Driver-specific buffer.
///
/// \throw NotImplementedException  : No driver on the device stack handles
///                                   this request.
///
/// \return Driver-specific return value.
///
void* Device::Control(unsigned operation, long long value, void* buffer)
{
    IoRequest ioreq;
    ioreq.DeviceIterator = m_stack.begin();
    ioreq.PrimaryDevice = this;

    // Search the device stack for a driver that handles this request.
    while (ioreq.DeviceIterator != ioreq.PrimaryDevice->m_stack.end())
    {
        DeviceRAII current = *ioreq.DeviceIterator;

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

///
/// \brief Create a device object.
///
/// \param path     : Path for new device object.
/// \param driver   : Driver to use for the device.
/// \param flags    : Object initialization flags.
///
/// \throw AlreadyExistsException       : An object with the same name already
///                                       exists.
/// \throw InvalidParameterException    : The path is empty or the driver was
///                                       not specified.
/// \throw NotADirectoryException       : The parent specified for the device
///                                       is not a directory.
///
/// \return RAII object representing the device.
///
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

///
/// \brief Send a query request.
///
/// \param object   : Object on which to operate.
/// \param type     : Operation to perform.
/// \param buffer   : Operation-specific data.
/// \param length   : Number of bytes to read or write.
/// \param start    : Offset at which to begin reading or writing.
///
/// \throw NotImplementedException  : No driver on the device stack handles
///                                   this request.
///
/// \return Operation-specific value.
///
long long Device::Query(void* object, QueryType type, void* buffer, long long length, long long start)
{
    IoRequest ioreq;
    ioreq.DeviceIterator = m_stack.begin();
    ioreq.PrimaryDevice = this;

    // Search the device stack for a driver that handles this request.
    while (ioreq.DeviceIterator != ioreq.PrimaryDevice->m_stack.end())
    {
        DeviceRAII current = *ioreq.DeviceIterator;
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

///
/// \brief Read data from the device.
///
/// \param buffer   : Buffer to store data.
/// \param length   : Maximum number of bytes to read.
/// \param start    : Offset from which to begin reading.
///
/// \throw NotImplementedException  : No driver on the device stack handles
///                                   this request.
///
/// \return Number of bytes read.
///
long long Device::Read(char* buffer, long long length, long long start)
{
    IoRequest ioreq;
    ioreq.DeviceIterator = m_stack.begin();
    ioreq.PrimaryDevice = this;

    // Search the device stack for a driver that handles this request.
    while (ioreq.DeviceIterator != ioreq.PrimaryDevice->m_stack.end())
    {
        DeviceRAII current = *ioreq.DeviceIterator;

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

///
/// \brief Write data to the device.
///
/// \param buffer   : Data to write.
/// \param length   : Number of bytes to write.
/// \param start    : Offset at which to begin writing.
///
/// \throw NotImplementedException  : No driver on the device stack handles
///                                   this request.
///
/// \return Number of bytes written.
///
long long Device::Write(const char* buffer, long long length, long long start)
{
    IoRequest ioreq;
    ioreq.DeviceIterator = m_stack.begin();
    ioreq.PrimaryDevice = this;

    // Search the device stack for a driver that handles this request.
    while (ioreq.DeviceIterator != ioreq.PrimaryDevice->m_stack.end())
    {
        DeviceRAII current = *ioreq.DeviceIterator;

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