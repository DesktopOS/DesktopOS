/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Executable loader
 *   Desktop Kernel Core Component
 **********************************************************/
#include "process_int.h"

#include <base/system/process.h>
#include <kernel/loader.h>
#include <kernel/random.h>
#include <kernel/system.h>

namespace desktop::kernel {

// System V auxiliary vector tags. Not in the kernel's reduced <elf.h>, which describes images
// rather than the initial stack. The C library uses its own <elf.h>; the values are fixed by the
// ABI.
constexpr uintptr_t kAuxNull = 0;
constexpr uintptr_t kAuxPageSize = 6;
constexpr uintptr_t kAuxEntry = 9;
constexpr uintptr_t kAuxHardwareCapabilities = 16;
constexpr uintptr_t kAuxSecure = 23;
constexpr uintptr_t kAuxRandom = 25;
constexpr uintptr_t kAuxHardwareCapabilities2 = 26;
constexpr uintptr_t kAuxExecFn = 31;

// Size of the AT_RANDOM block, fixed by the ABI. The C library seeds its stack guard from it.
constexpr size_t kAuxRandomSize = 16;

ImageLayout loadImage(AddressSpace &space, const std::string &name, const void *image) {
  ElfExecutable elf(name.c_str(), image);

  if (elf.ehdr()->e_type != ET_EXEC) {
    DbgPrintf("Process image is not a static executable (type %hu)", elf.ehdr()->e_type);
    throw InvalidFormatException();
  }

  ImageLayout layout = {nullptr, 0};

  for (ElfW(Half) i = 0; i < elf.ehdr()->e_phnum; ++i) {
    auto phdr = elf.phdr(i);
    if (phdr->p_type != PT_LOAD) {
      continue;
    }

    // Not below the arena either, since nothing is mapped there in any process.
    if ((phdr->p_vaddr < kUserArenaStart) || (phdr->p_vaddr >= kUserAddressLimit) ||
        (phdr->p_memsz > kUserAddressLimit - phdr->p_vaddr)) {
      DbgPrintf("Process segment %hu does not fit in user space above the arena's start", i);
      throw InvalidFormatException();
    }

    if (phdr->p_filesz > phdr->p_memsz) {
      DbgPrintf("Process segment %hu has more file than memory", i);
      throw InvalidFormatException();
    }

    MemoryPermissions permissions;
    if ((phdr->p_flags & (PF_W | PF_X)) == PF_W) {
      permissions = MemoryPermissions::kReadWrite;
    } else if ((phdr->p_flags & (PF_W | PF_X)) == PF_X) {
      permissions = MemoryPermissions::kReadExecute;
    } else if ((phdr->p_flags & (PF_R | PF_W | PF_X)) == PF_R) {
      permissions = MemoryPermissions::kRead;
    } else {
      DbgPrintf("Process segment %hu has unsupported permissions %x", i, phdr->p_flags);
      throw InvalidFormatException();
    }

    auto address = reinterpret_cast<void *>(phdr->p_vaddr);

    // Pages arrive zeroed, which supplies the zero-fill for a segment whose memory size exceeds its
    // file size. Filled by allocate rather than copyIn, which would refuse a read-only segment.
    space.allocate(address, phdr->p_memsz, permissions, addPtr(image, phdr->p_offset),
                   phdr->p_filesz);

    layout.imageEnd = std::max(layout.imageEnd, phdr->p_vaddr + phdr->p_memsz);

    DbgPrintf("Process segment %hu: %p +%lx (%lx in file), flags %x", i,
              reinterpret_cast<void *>(phdr->p_vaddr), phdr->p_memsz, phdr->p_filesz,
              phdr->p_flags);
  }

  if (!elf.ehdr()->e_entry || (elf.ehdr()->e_entry >= kUserAddressLimit)) {
    throw InvalidFormatException();
  }

  layout.entryPoint = reinterpret_cast<void *>(elf.ehdr()->e_entry);
  return layout;
}

// Writes the System V initial process stack at the top of the stack allocated here and returns the
// entry point's initial stack pointer.
//
// The ABI fixes the layout, from the returned pointer up: argc, argument pointers, null,
// environment pointers, null, then tag/value pairs ending in AT_NULL, with the strings above all of
// it. The C library walks this before main, so a mistake here shows up as a fault inside the C
// library.
void *buildEntryStack(AddressSpace &space, const std::string &name,
                      const std::vector<std::string> &args, void *entryPoint, SystemHandle system) {
  space.allocate(reinterpret_cast<void *>(kUserStackTop - kUserStackSize), kUserStackSize,
                 MemoryPermissions::kReadWrite);

  // With no arguments, argument zero is the image name, as programs printing their own name expect.
  std::vector<std::string> arguments = args;
  if (arguments.empty()) {
    arguments.push_back(name);
  }

  // Strings go at the very top first, so their addresses are known before the vectors are written.
  uintptr_t top = kUserStackTop;

  auto pushBytes = [&](const void *data, size_t size) {
    top -= size;
    space.copyIn(reinterpret_cast<void *>(top), data, size);
    return top;
  };

  // From the generator whether or not it is seeded: this is the first process, and on a machine
  // with no other entropy source, the driver that would seed the generator is started by it.
  uint8_t seed[kAuxRandomSize];
  randomRead(seed, sizeof(seed));
  auto randomAddress = pushBytes(seed, sizeof(seed));

  std::vector<uintptr_t> argumentAddresses;
  argumentAddresses.reserve(arguments.size());
  for (const auto &argument : arguments) {
    argumentAddresses.push_back(pushBytes(argument.c_str(), argument.size() + 1));
  }

  // The auxiliary vector. A static image finds its program headers through __ehdr_start and does
  // not need AT_PHDR, so these entries are for programs to read, not for C library startup. The
  // Loader passes AT_HWCAP and AT_HWCAP2 on to every process it builds.
  uint64_t hwcap, hwcap2;
  processorCapabilities(hwcap, hwcap2);
  const uintptr_t auxiliary[][2] = {
      {kAuxPageSize, kPageSize},
      {kAuxEntry, reinterpret_cast<uintptr_t>(entryPoint)},
      {kAuxHardwareCapabilities, hwcap},
      {kAuxHardwareCapabilities2, hwcap2},
      {kAuxSecure, 0},
      {kAuxRandom, randomAddress},
      {kAuxExecFn, argumentAddresses.front()},
      {desktop::base::kAuxSystem, static_cast<uintptr_t>(static_cast<uint64_t>(system))},
      {desktop::base::kAuxStack, kUserStackTop - kUserStackSize},
      {desktop::base::kAuxStackSize, kUserStackSize},
      {kAuxNull, 0},
  };

  // The rest is machine words. Size the whole block first so alignment is applied once, at the
  // bottom: the ABI requires a 16-byte aligned stack pointer at entry, and padding afterwards would
  // move it.
  size_t words = 1                              // The argument count.
                 + argumentAddresses.size() + 1 // The argument vector and its terminator.
                 + 1                            // The empty environment's terminator.
                 + sizeof(auxiliary) / sizeof(uintptr_t);

  // An odd number of words would leave the stack pointer eight bytes off 16-byte alignment.
  top = alignDown(top - words * sizeof(uintptr_t), 16);

  std::vector<uintptr_t> block;
  block.reserve(words);
  block.push_back(argumentAddresses.size());
  for (auto address : argumentAddresses) {
    block.push_back(address);
  }

  block.push_back(0);

  // No environment yet, but the terminating null is still required: the C library reads until it
  // finds one and expects the auxiliary vector right after.
  block.push_back(0);

  for (const auto &entry : auxiliary) {
    block.push_back(entry[0]);
    block.push_back(entry[1]);
  }

  space.copyIn(reinterpret_cast<void *>(top), block.data(), block.size() * sizeof(uintptr_t));

  return reinterpret_cast<void *>(top);
}

ThreadRef loadInitialProcess(const std::string &name, const void *image,
                             const std::vector<std::string> &args) {
  if (!image) {
    throw InvalidParameterException();
  }

  auto process = Process::create(name);

  // Essential, and supervised by the kernel rather than by a Loader, since it is the Loader. See
  // Process::makeInitial.
  process->makeInitial();

  // The kernel creates the system authority once, for the one process it starts. Every later
  // process is built by this Loader and only receives a duplicate it chooses to pass through
  // processCreate.
  auto system = SystemHandle(process->handles().add(System::create(), SystemRights::kAll));

  // Likewise the authority to make executable memory, which it needs to place every other
  // program's code and passes on only to programs whose manifests ask for it.
  process->setAddressSpaceRights(AddressSpaceRights::kAll);

  auto &space = process->addressSpace();
  auto layout = loadImage(space, name, image);

  // The anonymous mapping arena, starting one page above the image and ending one page below the
  // stack, so running off either end faults.
  auto arenaStart = alignUp(layout.imageEnd, kPageSize) + kPageSize;
  auto arenaLimit = kUserStackTop - kUserStackSize - kPageSize;

  if (arenaStart >= arenaLimit) {
    DbgPrintf("Process image leaves no room for anonymous mappings");
    throw InvalidFormatException();
  }

  space.setArena(arenaStart, arenaLimit);

  auto stackTop = buildEntryStack(space, name, args, layout.entryPoint, system);
  DbgPrintf("Process entry point %p, stack top %p, mappings %p-%p", layout.entryPoint, stackTop,
            reinterpret_cast<void *>(arenaStart), reinterpret_cast<void *>(arenaLimit));

  return Thread::create(process, layout.entryPoint, stackTop);
}
} // namespace desktop::kernel
