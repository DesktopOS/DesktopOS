/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   PCI bus driver
 *   Desktop Core Driver
 **********************************************************/
#include <cstdint>
#include <cstdio>
#include <muon/debug.h>
#include <muon/io.h>
#include <muon/object.h>
#include <muon/types.h>
using namespace Desktop::Kernel;

namespace Desktop::Drivers
{

    class Pci : public Object
    {
    public:
        Pci(const std::string &path, uint8_t bus, uint8_t device, uint8_t function, uint16_t vendorId,
            uint16_t deviceId);

        size_t GetAttribute(const std::string &name, void *buffer, size_t length) override;
        std::vector<std::string> GetAttributeList() override;

    private:
        uint8_t m_bus;
        uint8_t m_classCode;
        uint8_t m_device;
        uint16_t m_deviceId;
        uint8_t m_function;
        uint8_t m_progIf;
        uint8_t m_revisionId;
        uint8_t m_subclass;
        uint16_t m_vendorId;
    };

    static uint32_t ReadRegister(uint8_t bus, uint8_t device, uint8_t function, uint8_t reg)
    {
        uint32_t address = 0x80000000 | (bus << 16) | (((device << 3) | function) << 8) | (reg & 0xfc);
        WritePort32(0xcf8, address);
        return ReadPort32(0xcfc);
    }

    static void WriteRegister(uint8_t bus, uint8_t device, uint8_t function, uint8_t reg,
                              uint32_t value)
    {
        uint32_t address = 0x80000000 | (bus << 16) | (((device << 3) | function) << 8) | (reg & 0xfc);
        WritePort32(0xcf8, address);
        WritePort32(0xcfc, value);
    }

    Pci::Pci(const std::string &path, uint8_t bus, uint8_t device, uint8_t function, uint16_t vendorId,
             uint16_t deviceId)
        : Object(path, InternalFlags::Directory | InternalFlags::Persistent), m_bus(bus),
          m_device(device), m_deviceId(deviceId), m_function(function), m_vendorId(vendorId)
    {
        auto data = ReadRegister(bus, device, function, 8);
        m_revisionId = data;
        m_progIf = data >> 8;
        m_subclass = data >> 16;
        m_classCode = data >> 24;

        data = ReadRegister(bus, device, function, 0x3c);
        data = (data & 0xffffff00) | 0xfe;
        WriteRegister(bus, device, function, 0x3c, data);

        InitializationComplete();
        StartDevice(vendorId, deviceId, m_classCode, m_subclass, m_revisionId, m_progIf, MakeShared());
    }

    size_t Pci::GetAttribute(const std::string &name, void *buffer, size_t length)
    {
        auto attr = ParseAttributeName(name);
        if (attr.first != AttributeNamespace::Device)
        {
            return Object::GetAttribute(name, buffer, length);
        }

        if (attr.second == "BAR0")
        {
            if (length >= sizeof(uint32_t))
            {
                *reinterpret_cast<uint32_t *>(buffer) = ReadRegister(m_bus, m_device, m_function, 0x10);
            }

            return sizeof(uint32_t);
        }

        throw NotFoundException();
    }

    std::vector<std::string> Pci::GetAttributeList()
    {
        std::vector<std::string> list;
        list.push_back("Device.BAR0");
        return Object::GetAttributeList(list);
    }

    extern "C" Export void AddDevice(ObjectRef parent)
    {
        for (uint8_t bus = 0; bus < 255; ++bus)
        {
            for (uint8_t device = 0; device < 32; ++device)
            {
                for (uint8_t function = 0; function < 8; ++function)
                {
                    auto data = ReadRegister(bus, device, function, 0);
                    uint16_t deviceId = data >> 16;
                    uint16_t vendorId = data;

                    if (vendorId != 0xffff)
                    {
                        char name[9];
                        snprintf(name, sizeof(name), "%02x:%02x.%x", bus, device, function);
                        new Pci(parent->GetPath() + '/' + name, bus, device, function, vendorId,
                                deviceId);
                    }
                }
            }
        }
    }

    extern "C" Export void InitializeDriver(DriverRef driver)
    {
        Object::Create("/System/Devices/Acpi", Object::CreateFlags::Directory);
    }
}
