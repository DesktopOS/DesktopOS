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


Device::Device(const Info& info, int flags)
    : Object(flags), m_context(nullptr), m_info(info)
{
    m_initialized = Event::Create();
    m_stack.push_front(MakeShared());

    SetAttribute("Bus", info.Bus);
    SetAttribute("ClassCode", info.ClassCode);
    SetAttribute("Device", info.Device);
    SetAttribute("DeviceId", info.DeviceId);
    SetAttribute("FullId", info.FullId);
    SetAttribute("Function", info.Function);
    SetAttribute("InterruptLine", info.InterruptLine);
    SetAttribute("ProgIf", info.ProgIf);
    SetAttribute("RevisionId", info.RevisionId);
    SetAttribute("Subclass", info.Subclass);

    if (m_info.Driver && !m_info.Driver->m_addDevice)
    {
        m_initialized->SetStatus(true);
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
    m_initialized->Wait();

    IoRequest ioreq;
    ioreq.DeviceIterator = m_stack.begin();
    ioreq.PrimaryDevice = this;

    // Search the device stack for a driver that handles this request.
    while (ioreq.DeviceIterator != ioreq.PrimaryDevice->m_stack.end())
    {
        DeviceRAII current = *ioreq.DeviceIterator;

        if (current->m_info.Driver->m_control)
        {
            ioreq.CurrentDevice = current;
            ioreq.Context = current->m_context;
            return current->m_info.Driver->m_control(ioreq, operation, value, buffer);
        }

        ++ioreq.DeviceIterator;
    }

    throw NotImplementedException();
}

DeviceRAII Device::Create(const std::string& path, const Info& info, int flags)
{
    if (path.empty())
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
            Device* newDevice = new Device(info, flags);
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

void Device::DoInitialization()
{
    Lock lock(m_lock);
    DbgPrintf("DoInitialization %x", this);

    try
    {
        if (m_info.Driver)
        {
            m_context = m_info.Driver->m_addDevice(MakeShared());
        }
        else
        {
            TryMatchingDrivers();
        }
    }
    catch (...)
    {
        m_info.Driver.reset();
    }

    m_initThread.reset();
    m_initialized->SetStatus(true);
}

void Device::InitializationThread(void* context)
{
    Device* device = reinterpret_cast<Device*>(context);
    device->DoInitialization();
}

void Device::Initialize(bool wait)
{
    {
        Lock lock(m_lock);

        if (!m_initialized->GetStatus() && !m_initThread)
        {
            Reference();
            m_initThread = Thread::Create(&Device::InitializationThread, 0, this);
        }
    }

    if (wait)
    {
        m_initialized->Wait();
    }
}

DeviceRAII Device::MakeShared()
{
    Reference();
    return std::shared_ptr<Device>(this, std::mem_fn(&Device::Close));
}

long long Device::Query(void* object, QueryType type, void* buffer, long long length, long long start)
{
    m_initialized->Wait();

    IoRequest ioreq;
    ioreq.DeviceIterator = m_stack.begin();
    ioreq.PrimaryDevice = this;

    // Search the device stack for a driver that handles this request.
    while (ioreq.DeviceIterator != ioreq.PrimaryDevice->m_stack.end())
    {
        DeviceRAII current = *ioreq.DeviceIterator;
        if (current->m_info.Driver->m_query)
        {
            ioreq.CurrentDevice = current;
            ioreq.Context = current->m_context;
            return current->m_info.Driver->m_query(ioreq, object, type, buffer, length, start);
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
    m_initialized->Wait();

    IoRequest ioreq;
    ioreq.DeviceIterator = m_stack.begin();
    ioreq.PrimaryDevice = this;

    // Search the device stack for a driver that handles this request.
    while (ioreq.DeviceIterator != ioreq.PrimaryDevice->m_stack.end())
    {
        DeviceRAII current = *ioreq.DeviceIterator;

        if (current->m_info.Driver->m_read)
        {
            ioreq.CurrentDevice = current;
            ioreq.Context = current->m_context;
            return current->m_info.Driver->m_read(ioreq, buffer, length, start);
        }

        ++ioreq.DeviceIterator;
    }

    throw NotImplementedException();
}

void Device::TryMatchingDrivers()
{
    if (m_info.FullId.empty())
    {
        if ((m_info.ClassCode == 1) && (m_info.Subclass == 1))
        {
            m_info.Driver = Open<Driver>("/System/Drivers/Ide");
        }
    }
    else
    {
        if (m_info.FullId == "DiskDrive")
        {
            m_info.Driver = Open<Driver>("/System/Drivers/DiskDrive");
        }
    }

    if (m_info.Driver)
    {
        if (m_info.Driver->m_addDevice)
        {
            m_context = m_info.Driver->m_addDevice(MakeShared());
        }
    }
    else
    {
        throw NotImplementedException();
    }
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
    m_initialized->Wait();

    IoRequest ioreq;
    ioreq.DeviceIterator = m_stack.begin();
    ioreq.PrimaryDevice = this;

    // Search the device stack for a driver that handles this request.
    while (ioreq.DeviceIterator != ioreq.PrimaryDevice->m_stack.end())
    {
        DeviceRAII current = *ioreq.DeviceIterator;

        if (current->m_info.Driver->m_write)
        {
            ioreq.CurrentDevice = current;
            ioreq.Context = current->m_context;
            return current->m_info.Driver->m_write(ioreq, buffer, length, start);
        }

        ++ioreq.DeviceIterator;
    }

    throw NotImplementedException();
}


Device::Info::Info()
    : Bus(0), ClassCode(0), Device(0), DeviceId(0), Function(0), InterruptLine(0), ProgIf(0),
    RevisionId(0), Subclass(0), VendorId(0)
{
}