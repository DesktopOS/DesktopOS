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


///
/// \brief Initialize PCI driver.
///
/// Probes the PCI bus to find devices.
///
void Drivers::InitializeDriver(Kernel::Driver* driver)
{
    for (unsigned char bus = 0; bus < 255; bus++)
    {
        for (unsigned char device = 0; device < 32; device++)
        {         
            for (unsigned char func = 0; func < 8; func++)
            {
                auto deviceIdVendorId = Pci::ReadRegister(bus, device, func);

                if (deviceIdVendorId != 0xffffffff)
                {
                    auto classSubclassProgRev = Pci::ReadRegister(bus, device, func, 8);
                    DbgPrintf("PCI\\VEN_0x%X&DEV_0x%X&REV_0x%X&CLASS_0x%X", deviceIdVendorId & 0xffff, deviceIdVendorId >> 16, classSubclassProgRev & 0xff, classSubclassProgRev >> 24);
                }
            }
        }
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