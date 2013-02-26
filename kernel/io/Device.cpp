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


Device::Device(DriverRAII driver, int flags, const PnPData* pnpData)
    : Object(flags), m_context(nullptr), m_driver(driver), m_initialized(false)
{
    m_stack.push_front(MakeShared());

    if (pnpData)
    {
        SetAttribute("Bus", pnpData->Bus);
        SetAttribute("ClassCode", pnpData->ClassCode);
        SetAttribute("Device", pnpData->Device);
        SetAttribute("DeviceId", pnpData->DeviceId);
        SetAttribute("Function", pnpData->Function);
        SetAttribute("InterruptLine", pnpData->InterruptLine);
        SetAttribute("ProgIf", pnpData->ProgIf);
        SetAttribute("RevisionId", pnpData->RevisionId);
        SetAttribute("Subclass", pnpData->Subclass);
    }

    if (!driver->m_addDevice)
    {
        m_initialized = true;
    }
}

void Device::Attach(DeviceRAII device, Position position)
{
    Lock lock(m_lock);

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

void* Device::Control(unsigned operation, long long value, void* buffer)
{
    if (!m_initialized)
    {
        throw NotReadyException();
    }

    IoRequest ioreq;
    ioreq.DeviceIterator = m_stack.begin();
    ioreq.PrimaryDevice = this;

    // Search the device stack for a driver that handles this request.
    while (ioreq.DeviceIterator != ioreq.PrimaryDevice->m_stack.end())
    {
        DeviceRAII current = *ioreq.DeviceIterator;

        if (current->m_driver->m_deviceControl)
        {
            ioreq.CurrentDevice = current;
            ioreq.Context = current->m_context;
            return current->m_driver->m_deviceControl(ioreq, operation, value, buffer);
        }

        ++ioreq.DeviceIterator;
    }

    throw NotImplementedException();
}

DeviceRAII Device::Create(const std::string& path,
                          DriverRAII driver,
                          int flags,
                          const PnPData* pnpData)
{
    if (path.empty() || !driver)
    {
        throw InvalidParameterException();
    }

    DeviceRAII device;

    {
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
            Device* newDevice = new Device(driver, flags, pnpData);
            ObjectManager::Add(path, newDevice, token);
            device = newDevice->MakeShared();
        }
    }

    try
    {
        if (!(flags & Flags::DelayInitialization))
        {
            device->Initialize();
        }
    }
    catch (...)
    {
        device->Delete();
        throw;
    }

    return device;
}

void Device::Initialize()
{
    Lock lock(m_lock);

    if (!m_initialized)
    {
        m_context = m_driver->m_addDevice(MakeShared());
        m_initialized = true;
    }
}

DeviceRAII Device::MakeShared()
{
    Reference();
    return std::shared_ptr<Device>(this, std::mem_fn(&Device::Close));
}

long long Device::Query(void* object, QueryType type, void* buffer, long long length, long long start)
{
    if (!m_initialized)
    {
        throw NotReadyException();
    }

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
            return current->m_driver->m_query(ioreq, object, type, buffer, length, start);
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
    if (!m_initialized)
    {
        throw NotReadyException();
    }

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
            return current->m_driver->m_read(ioreq, buffer, length, start);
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
    if (!m_initialized)
    {
        throw NotReadyException();
    }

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
            return current->m_driver->m_write(ioreq, buffer, length, start);
        }

        ++ioreq.DeviceIterator;
    }

    throw NotImplementedException();
}


Device::PnPData::PnPData()
    : Bus(0), ClassCode(0), Device(0), DeviceId(0), Function(0), InterruptLine(0), ProgIf(0),
    RevisionId(0), Subclass(0), VendorId(0)
{
}