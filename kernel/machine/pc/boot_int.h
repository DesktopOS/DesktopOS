/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Boot and early initialization (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <algorithm>
#include <arch/boot.h>
#include <cstring>
#include <desktop/types.h>
#include <kernel/acpi.h>
#include <kernel/boot.h>
#include <kernel/boot_archive.h>
#include <kernel/commandline.h>
#include <kernel/debug.h>
#include <kernel/device_table.h>
#include <kernel/kernel.h>
#include <kernel/loader.h>
#include <kernel/memory.h>
#include <kernel/runtime.h>
#include <machine/multiboot2.h>

namespace desktop::kernel::boot {
// Every device the ACPI namespace describes, added to the builder. Returns how many, which is how
// many objects of device type carried a hardware or compatible identifier.
//
// Belongs after acpi::enable(): the namespace is not loaded and _STA has not been evaluated until
// AcpiInitializeObjects has run, so a walk before that reports devices the firmware would have said
// were not there.
size_t acpiDevices(DeviceTableBuilder &builder);
} // namespace desktop::kernel::boot
