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
        DiskDrive(Kernel::Device* device);

        long long Read(Kernel::IoRequest* request,
                       char* buffer,
                       long long length,
                       long long start);
    };
}