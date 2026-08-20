/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Boot archive
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <desktop/boot_archive.h>
#include <kernel/pageset.h>

namespace desktop::kernel {

// The archive itself, kept as a pageset so that user space can read what the kernel booted from.
// Machine-specific startup fills this in once it knows where the boot loader put the blob, instead
// of returning those pages to the free list, and nothing releases it: the memory is the archive,
// and there is no second copy to hand out later.
//
// Null on a machine whose startup has not been taught to do that yet.
extern PagesetRef BootArchivePageset;

} // namespace desktop::kernel
