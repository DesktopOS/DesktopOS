/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Acpi driver
 *   Desktop Core Driver
 **********************************************************/
#include "AcpiDesktop.h"

namespace Desktop::Drivers
{

    Device::Device(const char *name, const ACPI_DEVICE_INFO *info)
        : Object(std::string("/System/Devices/") + name,
                 InternalFlags::Directory | InternalFlags::Persistent)
    {
        InitializationComplete();
        StartDevice(info->HardwareId.String, MakeShared());
    }
}
