/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   PCI bus driver
*   Muon Core Driver
**********************************************************/
#include <cstdint>
#include <muon/io.h>
#include <muon/object.h>
#include <muon/types.h>
using namespace Muon::Kernel;


namespace Muon::Drivers {

class Pci : public Object
{
public:
    Pci();
};


static uint32_t ReadRegister(uint8_t bus, uint8_t device, uint8_t function, uint8_t reg)
{
    uint32_t address = 0x80000000 | (bus << 16) | (((device << 3) | function) << 8) | (reg & 0xfc);
    WritePort32(0xcf8, address);
    return ReadPort32(0xcfc);
}


static void WriteRegister(uint8_t bus,
                          uint8_t device,
                          uint8_t function,
                          uint8_t reg,
                          uint32_t value)
{
    uint32_t address = 0x80000000 | (bus << 16) | (((device << 3) | function) << 8) | (reg & 0xfc);
    WritePort32(0xcf8, address);
    WritePort32(0xcfc, value);
}


extern "C" Export void InitializeDriver(DriverRef driver)
{
    auto pciDir = Object::Create("/System/Devices/Pci", Object::CreateFlags::Directory);

    for (unsigned char bus = 0; bus < 255; ++bus)
    {
        for (unsigned char device = 0; device < 32; ++device)
        {         
            for (unsigned char function = 0; function < 8; ++function)
            {
                auto data = ReadRegister(bus, device, function, 0);
                auto vendorId = data & 0xffff;

                if (vendorId != 0xffff)
                {
                    data = ReadRegister(bus, device, function, 0x3c);
                    data = (data & 0xffffff00) | 0xfe;
                    WriteRegister(bus, device, function, 0x3c, data);
                }
            }
        }
    }
}
}
