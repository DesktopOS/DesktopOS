/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Input/output subsystem
*   Desktop Kernel Core Component
**********************************************************/
#pragma once
#include <const.h>
#include <kernel.h>
#include <list>
#include <object.h>
#include <string>

#define MAKE_DEVICE_RAII(x) std::shared_ptr<Device>(x, std::mem_fun(&Device::Close));
#define MAKE_DRIVER_RAII(x) std::shared_ptr<Driver>(x, std::mem_fun(&Driver::Close));

namespace Kernel
{
    class Device;

    struct IoRequest
    {
        void* Context;
        std::list<Device*>::iterator currentDevice;
        Device* device;
        Device* mainDevice;
    };

    class Driver : public Object
    {
        friend class Device;

    public:
        Driver(const std::string& name, int flags = 0, void* address = nullptr);

    private:
        typedef void (*InitFunction)();
        typedef void (*InitializeDriverFunction)(Driver*);

        void* (*m_addDevice)(Device*);
        int (*m_control)(void*, int, int, int, int, int, int);
        Status (*m_mount)(void*, void*, const char*);
        fileoffset (*m_read)(IoRequest*, char*, fileoffset, fileoffset);
        fileoffset (*m_write)(IoRequest*, const char*, fileoffset, fileoffset);
        fileoffset (*m_query)(void*, void*, QueryType, void*, fileoffset, fileoffset);
    } KernelExport;

    typedef std::shared_ptr<Device> DeviceRAII;
    typedef std::shared_ptr<Driver> DriverRAII;

    class Device : public Object
    {
    public:
        Device(Driver* driver, int flags);

        Status Attach(Device* filter, AttachPosition position = ATTACH_TOP);
        int Control(int code, int param1 = 0, int param2 = 0, int param3 = 0, int param4 = 0, int param5 = 0);
        static DeviceRAII Create(const std::string& path, Driver* driver, int flags = 0);
        fileoffset Query(void* object, QueryType type, void* buffer, fileoffset length, fileoffset start);
        fileoffset Read(char* buffer, fileoffset length, fileoffset start = 0);
        fileoffset Write(const char* buffer, fileoffset length=-1, fileoffset start=0);

        void* m_context;
        Driver* m_driver;
        std::list<Device*> m_stack;
    };

    struct LoadedDriver
    {
        LoadedDriver()
            : address(0)
        {}

        char	name[32];
        void*	address;
    };

    DriverRAII CreateDriver(const std::string& name, int flags = 0, void* start = nullptr);
    int IoControlNextDevice(IoRequest* ioreq, int code, int param1 = 0, int param2 = 0, int param3 = 0, int param4 = 0, int param5 = 0);
    fileoffset IoQueryNextDevice(IoRequest* ioreq, void* object, QueryType type, void* buffer, fileoffset length, fileoffset start);
    fileoffset IoReadNextDevice(IoRequest* ioreq, char* buffer, fileoffset length, fileoffset start);
    void IoRegisterInterrupt(int number, void (*handler)());
    fileoffset IoWriteNextDevice(IoRequest* ioreq, const char* buffer, fileoffset length, fileoffset start);
    Status SysAttachDevice(unsigned attachTo, unsigned filter, AttachPosition position = ATTACH_TOP);

    extern "C"
    {
        void defaultIsr();
        unsigned char IoReadPort(unsigned short port);
        unsigned short IoReadPort16(unsigned short port);
        unsigned IoReadPort32(unsigned port);
        void IoWritePort(unsigned short port, unsigned char val);
        void IoWritePort16(unsigned short port, unsigned short val);
        void IoWritePort32(unsigned port, unsigned val);
        void IoWaitPort();
    }
}