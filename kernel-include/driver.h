/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Driver support
*   Desktop Kernel Core Component
**********************************************************/
#pragma once
#include <io.h>

#define DriverExport    __attribute__((visibility("default"))) extern "C"

#define DriverDefaultAddDevice  DriverExport void* AddDevice() \
                                { \
                                    return reinterpret_cast<void*>(new DriverDefaultClass()); \
                                }
#define DriverDefaultControl    DriverExport fileoffset Control(Kernel::IoRequest* request, int code, int param1, int param2, int param3, int param4, int param5) \
                                { \
                                    return reinterpret_cast<DriverDefaultClass*>(request->Context)->Control(request, code, param1, param2, param3, param4, param5); \
                                }
#define DriverDefaultRead       DriverExport fileoffset Read(Kernel::IoRequest* request, char* buffer, fileoffset length, fileoffset start) \
                                { \
                                    return reinterpret_cast<DriverDefaultClass*>(request->Context)->Read(request, buffer, length, start); \
                                }
#define DriverDefaultWrite      DriverExport fileoffset Write(Kernel::IoRequest* request, const char* buffer, fileoffset length, fileoffset start) \
                                { \
                                    return reinterpret_cast<DriverDefaultClass*>(request->Context)->Write(request, buffer, length, start); \
                                }

namespace Drivers
{
    DriverExport void InitializeDriver(Kernel::Driver* driver);
}