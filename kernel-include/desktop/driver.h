/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Driver support
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <desktop/io.h>

#define DriverExport __attribute__((visibility("default"))) extern "C"

#define DriverDefaultAddDevice                                                                     \
  void *drivers::AddDevice(kernel::DeviceRAII device) {                                            \
    return reinterpret_cast<void *>(new DriverDefaultClass(device));                               \
  }
#define DriverDefaultControl                                                                       \
  void *drivers::Control(kernel::IoRequest &request, unsigned operation, long long value,          \
                         void *buffer) {                                                           \
    return reinterpret_cast<DriverDefaultClass *>(request.Context)                                 \
        ->Control(request, operation, value, buffer);                                              \
  }
#define DriverDefaultInitialize                                                                    \
  void drivers::InitializeDriver(kernel::DriverRAII driver) {                                      \
    DriverDefaultClass::InitializeDriver(driver);                                                  \
  }
#define DriverDefaultNotify                                                                        \
  void drivers::Notify(kernel::DeviceRAII device) { DriverDefaultClass::Notify(device); }
#define DriverDefaultQuery                                                                         \
  long long drivers::Query(kernel::IoRequest &request, void *object,                               \
                           kernel::Object::QueryType type, void *buffer, long long length,         \
                           long long start) {                                                      \
    return reinterpret_cast<DriverDefaultClass *>(request.Context)                                 \
        ->Query(request, object, type, buffer, length, start);                                     \
  }
#define DriverDefaultRead                                                                          \
  long long drivers::Read(kernel::IoRequest &request, char *buffer, long long length,              \
                          long long start) {                                                       \
    return reinterpret_cast<DriverDefaultClass *>(request.Context)                                 \
        ->Read(request, buffer, length, start);                                                    \
  }
#define DriverDefaultWrite                                                                         \
  long long drivers::Write(kernel::IoRequest &request, const char *buffer, long long length,       \
                           long long start) {                                                      \
    return reinterpret_cast<DriverDefaultClass *>(request.Context)                                 \
        ->Write(request, buffer, length, start);                                                   \
  }

namespace desktop::drivers {
DriverExport void *AddDevice(kernel::DeviceRAII device);
DriverExport void *Control(kernel::IoRequest &request, unsigned operation, long long value,
                           void *buffer);

DriverExport void InitializeDriver(kernel::DriverRAII driver);
DriverExport void Notify(kernel::DeviceRAII device);

long long Query(kernel::IoRequest &request, void *object, kernel::Object::QueryType type,
                void *buffer, long long length, long long start);

DriverExport long long Read(kernel::IoRequest &request, char *buffer, long long length,
                            long long start);

DriverExport long long Write(kernel::IoRequest &request, const char *buffer, long long length,
                             long long start);
} // namespace desktop::drivers