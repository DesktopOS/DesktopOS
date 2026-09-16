/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

// Auxiliary vector tags. These are the System V ones and are not in the kernel's cut-down <elf.h>,
// which describes images rather than the stack a process starts on. The C library reads them from
// its own <elf.h>; the values are fixed by the ABI and agree.
constexpr uintptr_t kAuxNull = 0;
constexpr uintptr_t kAuxPageSize = 6;
constexpr uintptr_t kAuxEntry = 9;
constexpr uintptr_t kAuxSecure = 23;
constexpr uintptr_t kAuxRandom = 25;
constexpr uintptr_t kAuxExecFn = 31;

// What AT_RANDOM points at. The C library seeds its stack guard from these bytes, so the size is
// fixed by the ABI.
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

    if ((phdr->p_vaddr >= kUserAddressLimit) ||
        (phdr->p_memsz > kUserAddressLimit - phdr->p_vaddr)) {
      DbgPrintf("Process segment %hu does not fit in user space", i);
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

    // The pages arrive zeroed, which is what a segment whose memory size exceeds its file size
    // wants for the remainder.
    space.allocate(address, phdr->p_memsz, permissions);
    space.copyIn(address, addPtr(image, phdr->p_offset), phdr->p_filesz);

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

// Writes the System V initial process stack into the top of the stack allocated here, and returns
// the stack pointer the entry point begins with.
//
// The layout is fixed by the ABI, from the returned pointer upwards: the argument count, the
// argument pointers, a null, the environment pointers, a null, then tag and value pairs ending in
// AT_NULL. The strings the vectors point at sit above all of it. The C library walks exactly this
// on the way to main, so an error here shows up as a fault inside it rather than as anything that
// names the stack.
void *buildEntryStack(AddressSpace &space, const std::string &name,
                      const std::vector<std::string> &args, void *entryPoint, SystemHandle system) {
  space.allocate(reinterpret_cast<void *>(kUserStackTop - kUserStackSize), kUserStackSize,
                 MemoryPermissions::kReadWrite);

  // Argument zero is the image name when the creator supplied nothing, which is what a program
  // printing its own name expects to find.
  std::vector<std::string> arguments = args;
  if (arguments.empty()) {
    arguments.push_back(name);
  }

  // Everything the vectors point at goes first, at the very top, so that the addresses are known
  // before the vectors that carry them are written.
  uintptr_t top = kUserStackTop;

  auto pushBytes = [&](const void *data, size_t size) {
    top -= size;
    space.copyIn(reinterpret_cast<void *>(top), data, size);
    return top;
  };

  // From the generator whether or not it is seeded: this is the first process, and the driver that
  // could still seed the generator on a machine with no other source is one it starts.
  uint8_t seed[kAuxRandomSize];
  randomRead(seed, sizeof(seed));
  auto randomAddress = pushBytes(seed, sizeof(seed));

  std::vector<uintptr_t> argumentAddresses;
  argumentAddresses.reserve(arguments.size());
  for (const auto &argument : arguments) {
    argumentAddresses.push_back(pushBytes(argument.c_str(), argument.size() + 1));
  }

  // The auxiliary vector. A statically linked image finds its own program headers through
  // __ehdr_start and does not need AT_PHDR, so the entries below are what a program reads for its
  // own sake rather than what the C library needs to start.
  const uintptr_t auxiliary[][2] = {
      {kAuxPageSize, kPageSize},
      {kAuxEntry, reinterpret_cast<uintptr_t>(entryPoint)},
      {kAuxSecure, 0},
      {kAuxRandom, randomAddress},
      {kAuxExecFn, argumentAddresses.front()},
      {desktop::base::kAuxSystem, static_cast<uintptr_t>(static_cast<uint64_t>(system))},
      {kAuxNull, 0},
  };

  // Everything from here down is machine words. Size the whole block first so that the alignment is
  // applied once, to the bottom: the ABI wants the entry point to see a sixteen byte aligned stack
  // pointer, and padding after the fact would move it.
  size_t words = 1                              // The argument count.
                 + argumentAddresses.size() + 1 // The argument vector and its terminator.
                 + 1                            // The empty environment's terminator.
                 + sizeof(auxiliary) / sizeof(uintptr_t);

  // An odd number of words would leave the stack pointer eight past a multiple of sixteen.
  top = alignDown(top - words * sizeof(uintptr_t), 16);

  std::vector<uintptr_t> block;
  block.reserve(words);
  block.push_back(argumentAddresses.size());
  for (auto address : argumentAddresses) {
    block.push_back(address);
  }

  block.push_back(0);

  // No environment yet. The terminating null still has to be there: the C library reads until it
  // finds one and then expects the auxiliary vector immediately after.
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

  // The kernel creates authority once, here, for the one process it starts. Every later process is
  // built by this Loader and can receive only a duplicate it chose to pass through processCreate.
  auto system = SystemHandle(process->handles().add(System::create(), SystemRights::kAll));

  auto &space = process->addressSpace();
  auto layout = loadImage(space, name, image);

  // The anonymous mapping arena. It begins one page above the image, so that running off the end of
  // the last segment faults rather than landing in the heap, and stops one page below the stack for
  // the same reason from the other side.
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
