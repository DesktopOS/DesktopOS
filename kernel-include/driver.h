/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Driver support
*   Desktop Kernel Core Component
**********************************************************/
#pragma once
#include <io.h>

#define DriverExport            __attribute__((visibility("default"))) extern "C"

#define DriverDefaultAddDevice  void* Drivers::AddDevice(Kernel::DeviceRAII device) \
                                { \
                                    return reinterpret_cast<void*>(new DriverDefaultClass(device)); \
                                }
#define DriverDefaultControl    void* Drivers::DeviceControl(Kernel::IoRequest& request, unsigned operation, long long value, void* buffer) \
                                { \
                                    return reinterpret_cast<DriverDefaultClass*>(request.Context)->Control(request, operation, value, buffer); \
                                }
#define DriverDefaultRead       long long Drivers::Read(Kernel::IoRequest& request, char* buffer, long long length, long long start) \
                                { \
                                    return reinterpret_cast<DriverDefaultClass*>(request.Context)->Read(request, buffer, length, start); \
                                }
#define DriverDefaultWrite      long long Drivers::Write(Kernel::IoRequest& request, const char* buffer, long long length, long long start) \
                                { \
                                    return reinterpret_cast<DriverDefaultClass*>(request.Context)->Write(request, buffer, length, start); \
                                }

namespace Drivers
{
    DriverExport void* AddDevice(Kernel::DeviceRAII device);

    DriverExport void* DeviceControl(Kernel::IoRequest& request,
                                     unsigned operation,
                                     long long value,
                                     void* buffer);

    DriverExport void* DriverControl(unsigned operation,
                                     long long value,
                                     void* buffer);

    DriverExport void InitializeDriver(Kernel::DriverRAII driver);

    DriverExport long long Read(Kernel::IoRequest& request,
                                char* buffer,
                                long long length,
                                long long start);

    DriverExport long long Write(Kernel::IoRequest& request,
                                 const char* buffer,
                                 long long length,
                                 long long start);
}