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
//-------------------------------//


void Drivers::InitializeDriver(Kernel::DriverRAII driver)
{
    for (unsigned char bus = 0; bus < 255; bus++)
    {
        for (unsigned char dev = 0; dev < 32; dev++)
        {         
            for (unsigned char func = 0; func < 8; func++)
            {
                Pci::Device device(bus, dev, func);

                if (device.IsValid())
                {
                    DbgPrintf("PCI\\VEN_0x%X&DEV_0x%X&REV_0x%X&CLASS_0x%X&SUBCLASS_0x%X", device.GetVendorId(), device.GetDeviceId(), device.GetRevisionId(), device.GetClassCode(), device.GetSubclass());

                    if (device.GetType() == Pci::Type::IdeController)
                    {
                        auto driver = Open<Driver>("/System/Drivers/Ide");
                        std::string path("/System/Devices/Bus_");
                        path.append(std::to_string(bus)).append("&Device_");
                        path.append(std::to_string(dev)).append("&Function_");
                        path.append(std::to_string(func));

                        DbgPrintf("Creating IDE controller '%s'", path.c_str());
                        Device::Create(path, driver, 0, &device.GetPnPData());
                    }
                }
            }
        }
    }
}


Pci::Device::Device(unsigned char bus, unsigned char device, unsigned char function)
{
    m_pnpData.Bus = bus;
    m_pnpData.Device = device;
    m_pnpData.Function = function;

    auto data = ReadRegister(bus, device, function, 0);
    m_pnpData.DeviceId = data >> 16;
    m_pnpData.VendorId = data;

    if (IsValid())
    {
        data = ReadRegister(bus, device, function, 8);
        m_pnpData.RevisionId = data;
        m_pnpData.ProgIf = data >> 8;
        m_pnpData.Subclass = data >> 16;
        m_pnpData.ClassCode = data >> 24;

        data = ReadRegister(bus, device, function, 0x3c);
        data = (data & 0xffffff00) | 0xfe;
        WriteRegister(bus, device, function, 0x3c, data);
        data = ReadRegister(bus, device, function, 0x3c);
        m_pnpData.InterruptLine = data;
    }
}

Pci::Class Pci::Device::GetClass()
{
    return static_cast<Class>(GetClassCode());
}

unsigned char Pci::Device::GetClassCode()
{
    return m_pnpData.ClassCode;
}

unsigned short Pci::Device::GetDeviceId()
{
    return m_pnpData.DeviceId;
}

const Device::PnPData& Pci::Device::GetPnPData()
{
    return m_pnpData;
}

unsigned char Pci::Device::GetProgIf()
{
    return m_pnpData.ProgIf;
}

unsigned char Pci::Device::GetRevisionId()
{
    return m_pnpData.RevisionId;
}

unsigned char Pci::Device::GetSubclass()
{
    return m_pnpData.Subclass;
}

Pci::Type Pci::Device::GetType()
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

unsigned short Pci::Device::GetVendorId()
{
    return m_pnpData.VendorId;
}

bool Pci::Device::IsValid()
{
    return (m_pnpData.DeviceId != 0xffff) || (m_pnpData.VendorId != 0xffff);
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