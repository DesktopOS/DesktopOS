/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   I/O manager
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <memory>
#include <muon/object.h>
#include <muon/runtime.h>


namespace Muon::Kernel
{
    class Driver;

    typedef std::shared_ptr<Driver> DriverRef;

    /*class IoRequest
    {
    public:
        enum Flags
        {
            Required = 1
        };

        void *ControlNext(unsigned code,
                          long long value = 0,
                          void *buffer = nullptr,
                          int flags = 0);

        void *Context;
        DeviceRef CurrentDevice;
        std::list<DeviceRAII>::iterator DeviceIterator;
        DeviceRef PrimaryDevice;
    };*/

    class Driver : public Object
    {
    public:
        Driver(const std::string &name, void *address = nullptr);
        ~Driver();
        static DriverRef Load(const std::string &name, void *address = nullptr);

    private:
        std::shared_ptr<ElfExecutable> m_elf;
        typedef void (*_initFunction)();
        typedef void (*InitializeDriverFunction)(DriverRef);
/*-        typedef void (*m_init)();
-        typedef void *(*m_addDevice)(DeviceRef);
-        typedef void *(*m_control)(IoRequest &, unsigned, long long, void *);
-        typedef void (*m_initializeDriver)(DriverRef);
-        typedef void *(*m_notify)(DeviceRef);-
-        typedef long long (*m_query)(IoRequest &,
-                                           void*,
-                                           QueryType,
-                                           void*,
-                                           long long,
-                                           long long);
-
-        typedef long long (*ReadFunction)(IoRequest&, char*, long long, long long);
-        typedef long long (*WriteFunction)(IoRequest&, const char*, long long, long long);*/

        void Initialize();
        DriverRef MakeShared();
/*-
-        AddDeviceFunction m_addDevice;
-        void* m_address;
-        ControlFunction m_control;
-        std::string m_filePath;
-        NotifyFunction m_notify;
-        QueryFunction m_query;
-        ReadFunction m_read;
-        WriteFunction m_write;*/
    };

  
/*    class DriverDatabase
    {
    public:
        static void FindMatchingDriver(Device::Info& info);

        static void NotifyDrivers(DeviceRAII device);
        static void ParseConfiguration(const char* configuration);

    private:
        static json::Object* m_bootDrivers;
    };
-
-    class Power
-    {
-    public:
-        ///
-        /// \brief Power off the computer.
-        ///
-        /// \return Does not return.
-        ///
-        static void Shutdown();
-    };
-}
\ No newline at end of file
+    uint8_t ReadPort8(uint16_t port);
+    uint16_t ReadPort16(uint16_t port);
+    uint32_t ReadPort32(uint16_t port);
+    void WritePort8(uint16_t port, uint8_t val);
+    void WritePort16(uint16_t port, uint16_t val);
+    void WritePort32(uint16_t port, uint32_t val);*/
}
