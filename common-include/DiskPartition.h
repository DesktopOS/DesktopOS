/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Disk partition driver
*   Desktop Core Driver
**********************************************************/
#pragma once

namespace Drivers
{
    class DiskPartition
    {
        friend void Drivers::InitializeDriver(Kernel::DriverRAII driver);

    public:
        DiskPartition(Kernel::DeviceRAII device);

        long long Read(Kernel::IoRequest& request,
                       char* buffer,
                       long long length,
                       long long start);

        long long Write(Kernel::IoRequest& request,
                        const char* buffer,
                        long long length,
                        long long start);

        static Kernel::DriverRAII m_driver;

    private:
        static char* m_bootSector;
        static int m_bootSectorOffset;
        Kernel::DeviceRAII m_disk;
        long long m_size;
        long long m_start;
    };
}