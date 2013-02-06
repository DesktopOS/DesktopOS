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


void Drivers::InitializeDriver(Kernel::Driver* driver)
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
                        DbgPrintf("IDE controller IF = %x", device.GetProgIf());
                    }
                }
            }
        }
    }
}


Pci::Device::Device(unsigned char bus, unsigned char device, unsigned char function)
    : m_bus(bus), m_classCode(0), m_device(device), m_function(function), m_progIf(0),
    m_retrievedClassSubclassProgRevision(false), m_revisionId(0), m_subclass(0)
{
    auto data = ReadRegister(bus, device, function, 0);
    m_deviceId = data >> 16;
    m_vendorId = data;
}

Pci::Class Pci::Device::GetClass()
{
    return static_cast<Class>(GetClassCode());
}

unsigned char Pci::Device::GetClassCode()
{
    InitClassSubclassProgRevision();
    return m_classCode;
}

unsigned short Pci::Device::GetDeviceId()
{
    return m_deviceId;
}

unsigned char Pci::Device::GetProgIf()
{
    InitClassSubclassProgRevision();
    return m_progIf;
}

unsigned char Pci::Device::GetRevisionId()
{
    InitClassSubclassProgRevision();
    return m_revisionId;
}

unsigned char Pci::Device::GetSubclass()
{
    InitClassSubclassProgRevision();
    return m_subclass;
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
    return m_vendorId;
}

bool Pci::Device::IsValid()
{
    return (m_deviceId != 0xffff) || (m_vendorId != 0xffff);
}

void Pci::Device::InitClassSubclassProgRevision()
{
    Lock lock(m_lock);

    if (!m_retrievedClassSubclassProgRevision)
    {
        auto data = ReadRegister(m_bus, m_device, m_function, 8);
        m_revisionId = data;
        m_progIf = data >> 8;
        m_subclass = data >> 16;
        m_classCode = data >> 24;
        m_retrievedClassSubclassProgRevision = true;
    }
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