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
#include <cstddef>
#include <cstring>
#include <desktop/types.h>
#include <kernel/acpi.h>
#include <kernel/boot.h>
#include <kernel/boot_archive.h>
#include <kernel/commandline.h>
#include <kernel/console.h>
#include <kernel/debug.h>
#include <kernel/device_table.h>
#include <kernel/kernel.h>
#include <kernel/loader.h>
#include <kernel/memory.h>
#include <kernel/runtime.h>
#include <machine/boot_info.h>

namespace desktop::kernel::boot {
// Every device the ACPI namespace describes, added to the builder. Returns how many, which is how
// many objects of device type carried a hardware or compatible identifier.
//
// Belongs after acpi::enable(): the namespace is not loaded and _STA has not been evaluated until
// AcpiInitializeObjects has run, so a walk before that reports devices the firmware would have said
// were not there.
size_t acpiDevices(DeviceTableBuilder &builder);

// Where the kernel arrives from the EFI loader, with the BootInfo already aliased into the kernel's
// view of low memory. Named by kernel/arch/x86_64/startup.S, which is why the signature may not
// change without changing the mangled name there.
void startup(const BootInfo *bootInfo);

// The ACPI root system description pointer the firmware published, for AcpiOsGetRootPointer.
physaddr_t acpiRootPointer();

// The scanout the firmware left running, as the loader described it. False when the machine
// published none or described one this kernel cannot draw into.
bool bootFramebuffer(physaddr_t &base, uint64_t &size, FramebufferLayout &layout);
} // namespace desktop::kernel::boot
