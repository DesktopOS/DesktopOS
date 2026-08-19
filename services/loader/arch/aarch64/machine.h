/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Object format, per architecture
 *   Desktop Loader
 **********************************************************/
#pragma once
#include <elf.h>

// What an image for this architecture says it is. The instruction set's, not the system's, and this
// is the only file that names it -- so an architecture is a directory here rather than a condition
// spread through the two places an object header is checked.
//
// Named machine.h rather than elf.h because this directory goes on the include path: a header
// called elf.h here would shadow the C library's for everything compiled after it.
namespace loader {

constexpr Elf64_Half kElfMachine = EM_AARCH64;
constexpr const char *kElfMachineName = "AArch64";
} // namespace loader
