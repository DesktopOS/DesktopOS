/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   System initialization thread
*   Desktop Kernel Core Component
**********************************************************/
#include <boot.h>
#include <debug.h>
#include <exception>
#include <io.h>
#include <kernel.h>
#include <process.h>
#include <runtime.h>
using namespace Kernel;

unsigned keUptime;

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
    /*
    ObjectRAII bootDisk;
    if ((keMultiboot->boot_device & 0xFF000000) == 0x80000000)
        bootDisk = Open("/System/Devices/Hard Disk/Partition 1");
    else if ((keMultiboot->boot_device & 0xFF000000) > 0x80000000)
        bootDisk = Open("/System/Devices/CD-ROM");
    else
        bootDisk = Open("/System/Devices/Floppy");

    if (!bootDisk)
    {
        Panic("Could not open boot drive", reinterpret_cast<void*>(keMultiboot->boot_device));
    }

    if ((keMultiboot->boot_device & 0xFF000000) > 0x80000000)
    {
        if (ObMount(bootDisk.get(), "/Boot Disk", "Cdfs") != STATUS_OK)
            Panic("Desktop could not recognize the filesystem on the boot drive");
    }
    else
    {
        if (ObMount(bootDisk.get(), "/Boot Disk", "Fat") != STATUS_OK)
            Panic("Desktop could not recognize the filesystem on the boot drive");
    }
    console->Write(".");

#ifdef KDEBUGDISABLED
    CreateDriver("/Boot Disk/Desktop/Drivers/ConsoleLog");
    if (GetError() == STATUS_OK)
    {
        Device* log = (Device*)Open("/System/Devices/Layered/ConsoleLog");
        console->Attach(log);
        console->Write("\nDebugging enabled, using COM1\n");
    }
#endif

    if ((keMultiboot->boot_device & 0xFF000000) == 0)
    {
        CreateDriver("/Boot Disk/Desktop/Drivers/Cache");
        ObjectRAII cache = Open("/System/Devices/Layered/Cache");
            static_cast<Device*>(bootDisk.get())->Attach(static_cast<Device*>(cache.get()));
    }

    ObChangeDirectory("/Boot Disk/Desktop");
    console->Write(".");

    keInitState = PHASE_6_COMPLETE;

    CreateProcess("/Boot Disk/Desktop/System/System Loader");*/
}

void Kernel::TerminateHandler()
{
    static int tried_throw = 0;
    try
    {
        if (!tried_throw++)
        {
            throw;
        }
    }
    catch (std::exception& e)
    {
        Panic(e.what());
    }

    Panic("An unexpected exception has occurred");
}

unsigned Kernel::GetUptime()
{
    return keUptime * 10;
}

void Kernel::Breakpoint()
{
}