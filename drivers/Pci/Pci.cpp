/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   PCI bus driver
 *   Desktop Core Driver
 **********************************************************/
#include <driver.h>
#include <io.h>
#include "Pci.h"
using namespace Drivers;
using namespace Kernel;

//--- Built-in driver support ---//
#define DriverDefaultClass Pci
DriverDefaultAddDevice;
DriverDefaultInitialize;
//-------------------------------//


Pci::Pci(DeviceRAII device)
{
    for (unsigned char bus = 0; bus < 255; bus++)
    {
        for (unsigned char dev = 0; dev < 32; dev++)
        {         
            for (unsigned char func = 0; func < 8; func++)
            {
                BusDevice device(bus, dev, func);

                if (device.IsValid())
                {
                    DbgPrintf("PCI\\VEN_0x%X&DEV_0x%X&REV_0x%X&CLASS_0x%X&SUBCLASS_0x%X", device.GetVendorId(), device.GetDeviceId(), device.GetRevisionId(), device.GetClassCode(), device.GetSubclass());

                    std::string path("/System/Devices/Pci/Bus_");
                    path += std::to_string(bus) + "&Device_" + std::to_string(dev) +
                            "&Function_" + std::to_string(func);
                    Device::Create(path, device.GetDeviceInfo());
                }
            }
        }
    }
}

void Pci::InitializeDriver(Kernel::DriverRAII driver)
{
    Device::Info info;
    info.Driver = driver;
    Device::Create("/System/Devices/Pci", info, CreateObjectFlags::Directory);
}

Pci::BusDevice::BusDevice(unsigned char bus, unsigned char device, unsigned char function)
{
    m_deviceInfo.Bus = bus;
    m_deviceInfo.Device = device;
    m_deviceInfo.Function = function;

    auto data = ReadRegister(bus, device, function, 0);
    m_deviceInfo.DeviceId = data >> 16;
    m_deviceInfo.VendorId = data;

    if (IsValid())
    {
        data = ReadRegister(bus, device, function, 8);
        m_deviceInfo.RevisionId = data;
        m_deviceInfo.ProgIf = data >> 8;
        m_deviceInfo.Subclass = data >> 16;
        m_deviceInfo.ClassCode = data >> 24;

        data = ReadRegister(bus, device, function, 0x3c);
        data = (data & 0xffffff00) | 0xfe;
        WriteRegister(bus, device, function, 0x3c, data);
        data = ReadRegister(bus, device, function, 0x3c);
        m_deviceInfo.InterruptLine = data;
    }
}

Pci::Class Pci::BusDevice::GetClass()
{
    return static_cast<Class>(GetClassCode());
}

unsigned char Pci::BusDevice::GetClassCode()
{
    return m_deviceInfo.ClassCode;
}

unsigned short Pci::BusDevice::GetDeviceId()
{
    return m_deviceInfo.DeviceId;
}

const Device::Info& Pci::BusDevice::GetDeviceInfo()
{
    return m_deviceInfo;
}

unsigned char Pci::BusDevice::GetProgIf()
{
    return m_deviceInfo.ProgIf;
}

unsigned char Pci::BusDevice::GetRevisionId()
{
    return m_deviceInfo.RevisionId;
}

unsigned char Pci::BusDevice::GetSubclass()
{
    return m_deviceInfo.Subclass;
}

Pci::Type Pci::BusDevice::GetType()
{
    switch (GetClass())
    {
    case Class::Legacy:
        if ((GetSubclass() == 1) && (GetProgIf() == 1))
        {
            return Type::Vga;
        }
        else
        {
            return Type::Unknown;
        }

    case Class::MassStorageController:
        switch (GetSubclass())
        {
        case 0:
            return Type::ScsiController;
        case 1:
            return Type::IdeController;
        case 2:
            return Type::FloppyDiskController;
        case 3:
            return Type::IpiController;
        case 4:
            return Type::RaidController;
        default:
            return Type::OtherMassStorageController;
        }

    default:
        return Type::Unknown;
    }
}

unsigned short Pci::BusDevice::GetVendorId()
{
    return m_deviceInfo.VendorId;
}

bool Pci::BusDevice::IsValid()
{
    return (m_deviceInfo.DeviceId != 0xffff) || (m_deviceInfo.VendorId != 0xffff);
}


unsigned Pci::ReadRegister(unsigned char bus,
                           unsigned char device,
                           unsigned char function,
                           unsigned char reg)
{
    unsigned address = 0x80000000 | (bus << 16) | (((device << 3) | function) << 8) | (reg & 0xfc);
    Port::Write32(0xcf8, address);
    return Port::Read32(0xcfc);
}

void Pci::WriteRegister(unsigned char bus,
                        unsigned char device,
                        unsigned char function,
                        unsigned char reg,
                        unsigned value)
{
    unsigned address = 0x80000000 | (bus << 16) | (((device << 3) | function) << 8) | (reg & 0xfc);
    Port::Write32(0xcf8, address);
    return Port::Write32(0xcfc, value);
}