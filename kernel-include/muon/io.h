/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   I/O manager
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <memory>
#include <vector>
#include <muon/object.h>
#include <muon/runtime.h>

namespace Desktop::Kernel
{
    class Driver;

    typedef boost::intrusive_ptr<Driver> DriverRef;

    class Driver : public Object
    {
    public:
        Driver(const std::string &name, void *address = nullptr);
        void AddDevice(ObjectRef device);
        static DriverRef Load(const std::string &name, void *address = nullptr);
        void Unload();

    private:
        enum class State
        {
            Uninitialized,
            Reserved,
            InitCalled,
            Initialized
        };

        void Initialize();

        void (*m_addDevice)(ObjectRef);
        std::shared_ptr<ElfExecutable> m_elf;
        std::vector<ElfW(Phdr)> m_phdrs;
        size_t m_size;
        State m_state;
        void (*m_unload)();
    };

    Export uint8_t ReadPort8(uint16_t port);
    Export uint16_t ReadPort16(uint16_t port);
    Export uint32_t ReadPort32(uint16_t port);
    Export void StartDevice(const std::string &acpiId, ObjectRef device);
    Export void StartDevice(uint16_t vendorId, uint16_t deviceId, uint8_t classCode,
                            uint8_t subclass, uint8_t revisionId, uint8_t progIf, ObjectRef device);

    Export void WritePort8(uint16_t port, uint8_t val);
    Export void WritePort16(uint16_t port, uint16_t val);
    Export void WritePort32(uint16_t port, uint32_t val);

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
    -}*/
}
