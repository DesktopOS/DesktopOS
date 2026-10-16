/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Executable loader
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <kernel/address_space.h>
#include <kernel/process.h>
#include <string>
#include <vector>

namespace desktop::kernel {

// What loadImage placed.
struct ImageLayout {
  void *entryPoint;

  // The end of the highest segment, where the anonymous mapping arena can start.
  uintptr_t imageEnd;
};

// Places a statically linked executable into `space`.
//
// Static ET_EXEC only: every segment goes at its link address, so there is nothing to relocate and
// no interpreter to run. A dynamic image would need ElfExecutable's relocation code applied to user
// memory.
ImageLayout loadImage(AddressSpace &space, const std::string &name, const void *image);

// Allocates a stack at the top of the lower half of `space`, writes the System V initial process
// stack into it, and returns the entry point's initial stack pointer.
void *buildEntryStack(AddressSpace &space, const std::string &name,
                      const std::vector<std::string> &args, void *entryPoint, SystemHandle system);

// Builds the one process the kernel creates itself; the only caller of the two functions above. It
// is ordinary process creation with the loader's work done in the kernel: an empty process, an
// image in its address space, a stack, and one thread at the entry point.
//
// The thread is returned suspended, so the process can be built early in boot and started once the
// machine is up.
//
// Not reachable from a system call. Programs load other programs by creating an empty process and
// filling it in through its address space: the same steps, from user space.
ThreadRef loadInitialProcess(const std::string &name, const void *image,
                             const std::vector<std::string> &args = std::vector<std::string>());
} // namespace desktop::kernel
