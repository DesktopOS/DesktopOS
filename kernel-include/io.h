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

#define MAKE_DEVICE_RAII(x) std::shared_ptr<Device>(x, std::mem_fun(&Device::Close))
#define MAKE_DRIVER_RAII(x) std::shared_ptr<Driver>(x, std::mem_fun(&Driver::Close))

namespace Kernel
{
    class Device;
    class Driver;

    typedef std::shared_ptr<Device> DeviceRAII;
    typedef std::shared_ptr<Driver> DriverRAII;

    class IoRequest
    {
    public:
        enum Flags
        {
            Required = 1
        };

        void* ControlNext(unsigned code, long long value = 0, void* buffer = nullptr, int flags = 0);

        void* Context;
        DeviceRAII CurrentDevice;
        std::list<DeviceRAII>::iterator DeviceIterator;
        Device* PrimaryDevice;
    };

    class Driver : public Object
    {
        friend class Device;
        friend class IoRequest;

    public:
        Driver(const std::string& name, int flags = 0, void* address = nullptr);

        static DriverRAII Create(const std::string& name, int flags = 0, void* start = nullptr);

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
    };

    class Device : public Object
    {
    public:
        enum class Position
        {
            Bottom,
            Top
        };

        Device(Driver* driver, int flags);

        void Attach(DeviceRAII driver, Position position);
        void* Control(unsigned code, long long value = 0, void* buffer = nullptr);
        static DeviceRAII Create(const std::string& path, Driver* driver, int flags = 0);
        long long Query(void* object, QueryType type, void* buffer, long long length, long long start);
        long long Read(char* buffer, long long length, long long start = 0);
        long long Write(const char* buffer, long long length = -1, long long start = 0);

        void* m_context;
        Driver* m_driver;
        std::list<DeviceRAII> m_stack;
    };

    class Port
    {
    public:
        static unsigned char Read8(unsigned short port);
        static unsigned short Read16(unsigned short port);
        static unsigned Read32(unsigned short port);
        static void Wait();
        static void Write8(unsigned short port, unsigned char val);
        static void Write16(unsigned short port, unsigned short val);
        static void Write32(unsigned short port, unsigned val);
    };

    class Power
    {
    public:
        static void Shutdown();
    };
}