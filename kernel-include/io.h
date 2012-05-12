/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Input/output subsystem
*   Desktop Kernel Core Component
**********************************************************/
#pragma once
#include <const.h>
#include <list>
#include <object.h>
#include <string>

namespace Kernel
{
    class Driver : public Object
    {
    public:
        Driver(const std::string& name, int flags = 0, void* address = nullptr, unsigned size = 0);

        int (*control)(void*, int, int, int, int, int, int);
        Status (*mount)(void*, void*, const char*);
        fileoffset (*read)(void*, char* buffer, fileoffset length, fileoffset start);
        fileoffset (*query)(void*, void*, QueryType, void*, fileoffset, fileoffset);
        fileoffset (*write)(void*, const char* buffer, fileoffset length, fileoffset start);
    };

    class Device : public Object
    {
    public:
        Device(const std::string& name, unsigned flags, Driver* driver);

        Status Attach(Device* filter, AttachPosition position = ATTACH_TOP);
        int Control(int code, int param1 = 0, int param2 = 0, int param3 = 0, int param4 = 0, int param5 = 0);
        fileoffset Query(void* object, QueryType type, void* buffer, fileoffset length, fileoffset start);
        fileoffset Read(char* buffer, fileoffset length, fileoffset start = 0);
        fileoffset Write(const char* buffer, fileoffset length=-1, fileoffset start=0);

        std::list<Device*> m_stack;
        Driver* m_driver;
    };

    struct IoRequest
    {
        Device* device;
        Device* mainDevice;
        std::list<Device*>::iterator currentDevice;
    };

    struct LoadedDriver
    {
        LoadedDriver()
            : address(0)
        {}

        char	name[32];
        void*	address;
    };

    Driver* CreateDriver(const std::string& name, int flags=0, void* start=0, unsigned size=0);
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