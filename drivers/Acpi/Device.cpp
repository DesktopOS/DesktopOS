/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Acpi driver
 *   Desktop Core Driver
 **********************************************************/
#include "AcpiDesktop.h"

namespace desktop::drivers {

Device::Device(const char *name, const ACPI_DEVICE_INFO *info)
    : Object(std::string("/System/Devices/") + name,
             InternalFlags::kDirectory | InternalFlags::kPersistent) {
  initializationComplete();
  startDevice(info->HardwareId.String, makeShared());
}
} // namespace desktop::drivers
