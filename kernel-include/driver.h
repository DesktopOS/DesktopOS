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
#define DriverDefaultControl    void* Drivers::Control(Kernel::IoRequest& request, unsigned operation, long long value, void* buffer) \
                                { \
                                    return reinterpret_cast<DriverDefaultClass*>(request.Context)->Control(request, operation, value, buffer); \
                                }
#define DriverDefaultInitialize void Drivers::InitializeDriver(Kernel::DriverRAII driver) \
                                { \
                                    DriverDefaultClass::InitializeDriver(driver); \
                                }
#define DriverDefaultNotify     void Drivers::Notify(Kernel::DeviceRAII device) \
                                { \
                                    DriverDefaultClass::Notify(device); \
                                }
#define DriverDefaultQuery      long long Drivers::Query(Kernel::IoRequest& request, void* object, Kernel::Object::QueryType type, void* buffer, long long length, long long start) \
                                { \
                                    return reinterpret_cast<DriverDefaultClass*>(request.Context)->Query(request, object, type, buffer, length, start); \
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
    ///
    /// \brief Construct a new instance of the DriverDefaultClass.
    ///
    /// \param device   : Newly created device object.
    ///
    /// \return Pointer to DriverDefaultClass instance.
    ///
    DriverExport void* AddDevice(Kernel::DeviceRAII device);

    ///
    /// \brief Send a device control request to the DriverDefaultClass object.
    ///
    /// \param request  : Information about the request.
    /// \param code     : Driver-specific operation to perform.
    /// \param value    : Driver-specific value.
    /// \param buffer   : Driver-specific buffer.
    ///
    /// \return Driver-specific return value.
    ///
    DriverExport void* Control(Kernel::IoRequest& request,
                               unsigned operation,
                               long long value,
                               void* buffer);

    ///
    /// \brief Pass a driver initialization request to the DriverDefaultClass.
    ///
    /// \param driver   : Driver object.
    ///
    DriverExport void InitializeDriver(Kernel::DriverRAII driver);

    ///
    /// \brief Pass a notify message to the DriverDefaultClass.
    ///
    /// \param device   : Newly create device that triggered the notification.
    ///
    DriverExport void Notify(Kernel::DeviceRAII device);

    ///
    /// \brief Send a query request to the DriverDefaultClass object.
    ///
    /// \param request  : Information about the request.
    /// \param object   : Object on which to operate.
    /// \param type     : Operation to perform.
    /// \param buffer   : Operation-specific data.
    /// \param length   : Number of bytes to read or write.
    /// \param start    : Offset at which to begin reading or writing.
    ///
    /// \return Operation-specific value.
    ///
    long long Query(Kernel::IoRequest& request,
                    void* object,
                    Kernel::Object::QueryType type,
                    void* buffer,
                    long long length,
                    long long start);

    ///
    /// \brief Send a read request to the DriverDefaultClass object.
    ///
    /// \param request  : Information about the request.
    /// \param buffer   : Buffer into which data is read.
    /// \param length   : Number of bytes to read.
    /// \param start    : Offset from which to begin reading.
    ///
    /// \return Number of bytes read.
    ///
    DriverExport long long Read(Kernel::IoRequest& request,
                                char* buffer,
                                long long length,
                                long long start);

    ///
    /// \brief Send a write request to the DriverDefaultClass object.
    ///
    /// \param request  : Information about the request.
    /// \param buffer   : Data to write.
    /// \param length   : Number of bytes to write, or -1 to write until null terminator.
    /// \param start    : Offset at which to begin writing.
    ///
    /// \return Number of bytes written.
    ///
    DriverExport long long Write(Kernel::IoRequest& request,
                                 const char* buffer,
                                 long long length,
                                 long long start);
}