/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   System initialization thread
*   Desktop Kernel Core Component
**********************************************************/
#include <boot.h>
#include <io.h>
#include <object.h>
#include <sync.h>
#include <console.h>
using namespace Kernel;


///
/// \brief System initialization thread.
///
/// First thread that runs after scheduling is enabled. Responsible for loading
/// drivers, printing text to the console, and handing off control to the
/// usermode System Init process.
///
void Boot::SystemInit(void* context)
{
    DbgPrintf("SystemInit thread started");

    // Load and initialize the drivers listed in the Multiboot structure.
    LoadBootDrivers();

    auto console = Open<Device>("/System/Devices/Console");
    console->Write("Desktop Operating System\n");
    console->Write("Copyright (C) 2003-2013 Andrew Harper\n");
    console->Write("Version 1.0 Alpha\n\n");
    console->Write("System will shut down in 5 seconds");

    for (int i = 4; i >= 0; i--)
    {
        Sleep(1000);
        Drivers::Console::WriteAtPosition(console, std::to_string(i).c_str(), 25, 4);
    }

    Open("/System/Devices/Hard Drive/Partition 1/Fat/Desktop/Configuration/BootDriverRanking.json");

    Power::Shutdown();
}