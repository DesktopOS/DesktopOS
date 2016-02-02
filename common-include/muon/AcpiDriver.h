/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   ACPI driver
*   Muon Core Driver
**********************************************************/
#pragma once

namespace Muon
{
    class Acpi
    {
    public:
        Acpi(DeviceRAII device);

        void* Control(IoRequest& request,
                      unsigned operation,
                      long long value,
                      void* buffer);

        ///
        /// \brief Initialize ACPI subsystem and create Power device.
        ///
        /// \param driver   : ACPI driver object.
        ///
        static void InitializeDriver(DriverRAII driver);

        enum class PowerControl
        {
            BatteryInfo,
            Shutdown
        };
    };
}