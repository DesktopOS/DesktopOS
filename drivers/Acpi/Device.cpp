/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Acpi driver
*   Muon Core Driver
**********************************************************/
#include "AcpiMuon.h"

namespace Muon::Drivers {


Device::Device(const char *name, const ACPI_DEVICE_INFO *info)
    : Object(std::string("/System/Devices/") + name,
             InternalFlags::Directory | InternalFlags::Persistent)
{
    InitializationComplete();
    StartDevice(info->HardwareId.String, MakeShared());
}
}
