/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

  // The end of the highest segment, which is where the anonymous mapping arena can begin.
  uintptr_t imageEnd;
};

// Places a statically linked executable into `space`.
//
// Static and ET_EXEC only: every segment goes at the address it was linked for, so there is nothing
// to relocate and no interpreter to run. A dynamic user image would need the whole of
// ElfExecutable's relocation machinery pointed at user memory, which is a separate problem from
// getting to ring three.
ImageLayout loadImage(AddressSpace &space, const std::string &name, const void *image);

// Allocates a stack at the top of the lower half of `space` and writes the System V initial process
// stack into it, returning the stack pointer the entry point begins with.
void *buildEntryStack(AddressSpace &space, const std::string &name,
                      const std::vector<std::string> &args, void *entryPoint, SystemHandle system);

// The whole of what the kernel does for a process it builds itself, and the only caller of the two
// above. It is ordinary process creation with the loader's work done here: an empty process, an
// image placed in its address space, a stack, and one thread at the image's entry point.
//
// The thread comes back suspended, so that a process can be built before the console it will write
// to exists and started once it does.
//
// This is not reachable from a system call. A program loads another program by creating an empty
// process and filling it in through the address space, which is these same steps from the other
// side of the boundary.
ThreadRef loadInitialProcess(const std::string &name, const void *image,
                             const std::vector<std::string> &args = std::vector<std::string>());
} // namespace desktop::kernel
