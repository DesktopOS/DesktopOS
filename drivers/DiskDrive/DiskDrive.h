/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   IDE disk driver
 *   Desktop Core Driver
 **********************************************************/
#pragma once

namespace Drivers
{
    class DiskDrive
    {
    public:
        DiskDrive(Kernel::DeviceRAII device);

        ///
        /// \brief Initialize driver.
        ///
        /// \param driver   : DiskDrive driver object.
        ///
        static void InitializeDriver(Kernel::DriverRAII driver);

        long long Read(Kernel::IoRequest &request,
                       char *buffer,
                       long long length,
                       long long start);
    };
}