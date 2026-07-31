/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Driver support
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <muon/io.h>

#define DriverExport __attribute__((visibility("default"))) extern "C"

#define DriverDefaultAddDevice                                           \
    void *Drivers::AddDevice(Kernel::DeviceRAII device)                  \
    {                                                                    \
        return reinterpret_cast<void *>(new DriverDefaultClass(device)); \
    }
#define DriverDefaultControl                                                                                        \
    void *Drivers::Control(Kernel::IoRequest &request, unsigned operation, long long value, void *buffer)           \
    {                                                                                                               \
        return reinterpret_cast<DriverDefaultClass *>(request.Context)->Control(request, operation, value, buffer); \
    }
#define DriverDefaultInitialize                               \
    void Drivers::InitializeDriver(Kernel::DriverRAII driver) \
    {                                                         \
        DriverDefaultClass::InitializeDriver(driver);         \
    }
#define DriverDefaultNotify                         \
    void Drivers::Notify(Kernel::DeviceRAII device) \
    {                                               \
        DriverDefaultClass::Notify(device);         \
    }
#define DriverDefaultQuery                                                                                                                              \
    long long Drivers::Query(Kernel::IoRequest &request, void *object, Kernel::Object::QueryType type, void *buffer, long long length, long long start) \
    {                                                                                                                                                   \
        return reinterpret_cast<DriverDefaultClass *>(request.Context)->Query(request, object, type, buffer, length, start);                            \
    }
#define DriverDefaultRead                                                                                     \
    long long Drivers::Read(Kernel::IoRequest &request, char *buffer, long long length, long long start)      \
    {                                                                                                         \
        return reinterpret_cast<DriverDefaultClass *>(request.Context)->Read(request, buffer, length, start); \
    }
#define DriverDefaultWrite                                                                                      \
    long long Drivers::Write(Kernel::IoRequest &request, const char *buffer, long long length, long long start) \
    {                                                                                                           \
        return reinterpret_cast<DriverDefaultClass *>(request.Context)->Write(request, buffer, length, start);  \
    }

namespace Desktop::Drivers
{
    DriverExport void *AddDevice(Kernel::DeviceRAII device);
    DriverExport void *Control(Kernel::IoRequest &request,
                               unsigned operation,
                               long long value,
                               void *buffer);

    DriverExport void InitializeDriver(Kernel::DriverRAII driver);
    DriverExport void Notify(Kernel::DeviceRAII device);

    long long Query(Kernel::IoRequest &request,
                    void *object,
                    Kernel::Object::QueryType type,
                    void *buffer,
                    long long length,
                    long long start);

    DriverExport long long Read(Kernel::IoRequest &request,
                                char *buffer,
                                long long length,
                                long long start);

    DriverExport long long Write(Kernel::IoRequest &request,
                                 const char *buffer,
                                 long long length,
                                 long long start);
}