/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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
// Kernel entry from the EFI loader, with the BootInfo already aliased into the kernel's view of low
// memory. Referenced by mangled name from kernel/arch/x86_64/startup.S, so the signature must not
// change without updating it.
void startup(const BootInfo *bootInfo);

// The ACPI root system description pointer the firmware published, for AcpiOsGetRootPointer.
physaddr_t acpiRootPointer();

// The scanout the firmware left running, as the loader described it. False if there is none or the
// kernel cannot draw into it.
bool bootFramebuffer(physaddr_t &base, uint64_t &size, FramebufferLayout &layout);
} // namespace desktop::kernel::boot
