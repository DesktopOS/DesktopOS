/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   ACPI driver
*   Desktop Core Driver
**********************************************************/
#pragma once

namespace Drivers
{
    class Acpi
    {
    public:
        Acpi(Kernel::DeviceRAII device);

        void* Control(Kernel::IoRequest& request,
                      unsigned operation,
                      long long value,
                      void* buffer);

        enum class PowerControl
        {
            BatteryInfo,
            Shutdown
        };
    };
}