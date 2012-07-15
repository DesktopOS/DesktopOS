/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Input/output subsystem
*   Desktop Kernel Core Component
**********************************************************/
#pragma once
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
        typedef void (*_InitFunction)();
        typedef void* (*AddDeviceFunction)(Device*);
        typedef void* (*ControlFunction)(IoRequest*, unsigned, long long, void*);
        typedef void (*InitializeDriverFunction)(Driver*);
        typedef long long (*QueryFunction)(IoRequest*, void*, QueryType, void*, long long, long long);
        typedef long long (*ReadFunction)(IoRequest*, char*, long long, long long);
        typedef long long (*WriteFunction)(IoRequest*, const char*, long long, long long);

        AddDeviceFunction m_addDevice;
        ControlFunction m_control;
        QueryFunction m_query;
        ReadFunction m_read;
        WriteFunction m_write;
    } KernelExport;

    typedef std::shared_ptr<Device> DeviceRAII;
    typedef std::shared_ptr<Driver> DriverRAII;

    class Device : public Object
    {
    public:
        Device(Driver* driver, int flags);

        void* Control(unsigned code, long long value = 0, void* buffer = nullptr);
        static DeviceRAII Create(const std::string& path, Driver* driver, int flags = 0);
        long long Query(void* object, QueryType type, void* buffer, long long length, long long start);
        long long Read(char* buffer, long long length, long long start = 0);
        long long Write(const char* buffer, long long length = -1, long long start = 0);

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
    long long IoReadNextDevice(IoRequest* ioreq, char* buffer, long long length, long long start);
    void IoRegisterInterrupt(int number, void (*handler)());
    long long IoWriteNextDevice(IoRequest* ioreq, const char* buffer, long long length, long long start);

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