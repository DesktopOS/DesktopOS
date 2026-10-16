/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Boot archive
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <desktop/boot_archive.h>
#include <kernel/pageset.h>

namespace desktop::kernel {

// The boot archive, kept as a pageset so user space can read what the kernel booted from. Machine
// startup sets this once it knows where the boot loader placed the archive, instead of freeing
// those pages, and it is never released: the memory is the archive, and there is no second copy.
//
// Null on machines whose startup does not do this.
extern PagesetRef BootArchivePageset;

} // namespace desktop::kernel
