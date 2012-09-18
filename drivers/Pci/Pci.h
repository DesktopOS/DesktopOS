/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   PCI bus driver
*   Desktop Core Driver
**********************************************************/
#pragma once

namespace Drivers
{
    class Pci
    {
    public:
        static unsigned ReadRegister(unsigned char bus,
                                     unsigned char device,
                                     unsigned char function,
                                     unsigned char reg = 0);
    };
}