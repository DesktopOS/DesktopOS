/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Device manager
*   Desktop Kernel Core Component
**********************************************************/
#include <debug.h>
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

int Device::Control(int code, int param1, int param2, int param3, int param4, int param5)
{
    IoRequest ioreq;
    ioreq.currentDevice = m_stack.begin();
    ioreq.mainDevice = this;

    while (ioreq.currentDevice != ioreq.mainDevice->m_stack.end())
    {
        Device* current = *(ioreq.currentDevice);
        if (current->m_driver->m_control)
        {
            ioreq.device = current;
            ioreq.Context = current->m_context;
            return current->m_driver->m_control(&ioreq, code, param1, param2, param3, param4, param5);
        }
        ++(ioreq.currentDevice);
    }
    return STATUS_NOT_IMPLEMENTED;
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

fileoffset Device::Query(void* object, QueryType type, void* buffer, fileoffset length, fileoffset start)
{
    IoRequest ioreq;
    ioreq.currentDevice = m_stack.begin();
    ioreq.mainDevice = this;

    while (ioreq.currentDevice != ioreq.mainDevice->m_stack.end())
    {
        Device* current = *(ioreq.currentDevice);
        if (current->m_driver->m_query)
        {
            ioreq.device = current;
            ioreq.Context = current->m_context;
            return current->m_driver->m_query(&ioreq, object, type, buffer, length, start);
        }
        ++(ioreq.currentDevice);
    }
    return STATUS_NOT_IMPLEMENTED;
}

fileoffset Device::Read(char* buffer, fileoffset length, fileoffset start)
{
    IoRequest ioreq;
    ioreq.currentDevice = m_stack.begin();
    ioreq.mainDevice = this;

    while (ioreq.currentDevice != ioreq.mainDevice->m_stack.end())
    {
        Device* current = *(ioreq.currentDevice);
        if (current->m_driver->m_read)
        {
            ioreq.device = current;
            ioreq.Context = current->m_context;
            return current->m_driver->m_read(&ioreq, buffer, length, start);
        }
        ++(ioreq.currentDevice);
    }
    return STATUS_NOT_IMPLEMENTED;
}

fileoffset Device::Write(const char* buffer, fileoffset length, fileoffset start)
{
    IoRequest ioreq;
    ioreq.currentDevice = m_stack.begin();
    ioreq.mainDevice = this;

    while (ioreq.currentDevice != ioreq.mainDevice->m_stack.end())
    {
        Device* current = *(ioreq.currentDevice);
        if (current->m_driver->m_write)
        {
            ioreq.device = current;
            ioreq.Context = current->m_context;
            return current->m_driver->m_write(&ioreq, buffer, length, start);
        }
        ++(ioreq.currentDevice);
    }
    return STATUS_NOT_IMPLEMENTED;
}

Status Device::Attach(Device* filter, AttachPosition position)
{
    if (!filter)
        return INVALID_OBJECT_POINTER;
    if (!dynamic_cast<Device*>(filter))
        return STATUS_INCORRECT_TYPE;

    if (position == ATTACH_BOTTOM)
        m_stack.push_back(filter);
    else
        m_stack.push_front(filter);
    return STATUS_OK;
}

Status Kernel::SysAttachDevice(unsigned attachToHandle, unsigned filterHandle, AttachPosition position)
{
    Device* attachTo = (Device*)GetObjectFromHandle(attachToHandle);
    Device* filter = (Device*)GetObjectFromHandle(filterHandle);
    if (!attachTo || !filter)
        return STATUS_INVALID_HANDLE;
    if (!dynamic_cast<Device*>(attachTo) || !dynamic_cast<Device*>(filter))
        return STATUS_INCORRECT_TYPE;

    return attachTo->Attach(filter, position);
}

int Kernel::IoControlNextDevice(IoRequest* ioreq, int code, int param1, int param2, int param3, int param4, int param5)
{
    /*if (ioreq->currentDevice == ioreq->mainDevice->m_stack.end())
        Panic("Past end of device stack");

    list<Device*>::iterator cDevice = ioreq->currentDevice;
    ++(ioreq->currentDevice);

    while (ioreq->currentDevice != ioreq->mainDevice->m_stack.end())
    {
        Device* current = *(ioreq->currentDevice);
        if (current->m_driver->m_control)
        {
            ioreq->device = current;
            int ret = current->m_driver->m_control(ioreq, code, param1, param2, param3, param4, param5);
            ioreq->currentDevice = cDevice;
            ioreq->device = *(ioreq->currentDevice);
            return ret;
        }
        ++(ioreq->currentDevice);
    }
    ioreq->currentDevice = cDevice;
    return STATUS_NOT_IMPLEMENTED;*/
}

fileoffset Kernel::IoReadNextDevice(IoRequest* ioreq, char* buffer, fileoffset length, fileoffset start)
{
    /*if (ioreq->currentDevice == ioreq->mainDevice->m_stack.end())
        Panic("Past end of device stack");

    list<Device*>::iterator cDevice = ioreq->currentDevice;
    ++(ioreq->currentDevice);

    while (ioreq->currentDevice != ioreq->mainDevice->m_stack.end())
    {
        Device* current = *(ioreq->currentDevice);
        if (current->m_driver->m_read)
        {
            ioreq->device = current;
            fileoffset ret = current->m_driver->m_read(ioreq, buffer, length, start);
            ioreq->currentDevice = cDevice;
            ioreq->device = *(ioreq->currentDevice);
            return ret;
        }
        ++(ioreq->currentDevice);
    }
    ioreq->currentDevice = cDevice;
    return STATUS_NOT_IMPLEMENTED;*/
}

fileoffset Kernel::IoQueryNextDevice(IoRequest* ioreq, void* object, QueryType type, void* buffer, fileoffset length, fileoffset start)
{
    /*if (ioreq->currentDevice == ioreq->mainDevice->m_stack.end())
        Panic("Past end of device stack");

    list<Device*>::iterator cDevice = ioreq->currentDevice;
    ++(ioreq->currentDevice);

    while (ioreq->currentDevice != ioreq->mainDevice->m_stack.end())
    {
        Device* current = *(ioreq->currentDevice);
        if (current->m_driver->m_query)
        {
            ioreq->device = current;
            fileoffset ret = current->m_driver->m_query(ioreq, object, type, buffer, length, start);
            ioreq->currentDevice = cDevice;
            ioreq->device = *(ioreq->currentDevice);
            return ret;
        }
        ++(ioreq->currentDevice);
    }
    ioreq->currentDevice = cDevice;
    return 0;*/
}

fileoffset Kernel::IoWriteNextDevice(IoRequest* ioreq, const char* buffer, fileoffset length, fileoffset start)
{
    /*if (ioreq->currentDevice == ioreq->mainDevice->m_stack.end())
        Panic("Past end of device stack");

    list<Device*>::iterator cDevice = ioreq->currentDevice;
    ++(ioreq->currentDevice);

    while (ioreq->currentDevice != ioreq->mainDevice->m_stack.end())
    {
        Device* current = *(ioreq->currentDevice);
        if (current->m_driver->m_write)
        {
            ioreq->device = current;
            fileoffset ret = current->m_driver->m_write(ioreq, buffer, length, start);
            ioreq->currentDevice = cDevice;
            ioreq->device = *(ioreq->currentDevice);
            return ret;
        }
        ++(ioreq->currentDevice);
    }
    ioreq->currentDevice = cDevice;
    return STATUS_NOT_IMPLEMENTED;*/
}