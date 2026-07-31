/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   I/O initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/io.h>

namespace Desktop::Kernel::Boot
{

    void InitializeConsole()
    {
        Console = Object::Open("/System/Devices/Console");
    }

    void InitializeDriverDatabase(const char *configuration)
    {
        DriverDatabase = new json::Object();
        std::istringstream text(configuration);
        json::Reader::Read(*DriverDatabase, text);
    }

    void InitializeIo()
    {
        KernelExecutable.ProcessDynamic();
        Modules.push_back(KernelExecutable);
    }
}
