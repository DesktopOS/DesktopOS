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
using namespace Kernel;


///
/// \brief System initialization thread.
///
/// First thread that runs after scheduling is enabled. Responsible for loading
/// drivers, printing text to the console, and handing off control to the
/// usermode System Init process.
///
void Boot::SystemInit()
{
    DbgPrintf("SystemInit thread started");

    // Load and initialize the drivers listed in the Multiboot structure.
    LoadBootDrivers();

    ObjectRAII console = Open("/System/Devices/Console");
    console->Write("Desktop Operating System\n");
    console->Write("Copyright (C) 2003-2012 Andrew Harper\n");
    console->Write("Version 1.0 Alpha\n\n");
    console->Write("Loading...");
}