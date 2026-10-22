/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Program images
 *   Desktop Loader
 **********************************************************/
#include "image.h"

#include <base/handle.h>
#include <base/log.h>
#include <base/module.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/system/random.h>
#include <base/vmar.h>
#include <desktop/types.h>
#include <elf.h>
#include <string.h>

namespace desktop::loader {
namespace {
uintptr_t alignDown(uintptr_t value) { return value & ~(kPageSize - 1); }
uintptr_t alignUp(uintptr_t value) { return alignDown(value + kPageSize - 1); }

// The mapping permissions a segment's flags allow. Only combinations MemoryPermissions names, which
// covers everything linkers emit.
bool permissionsOf(Elf64_Word flags, desktop::MemoryPermissions &permissions) {
  switch (flags & (PF_R | PF_W | PF_X)) {
  case PF_R:
    permissions = desktop::MemoryPermissions::kRead;
    return true;

  case PF_R | PF_W:
    permissions = desktop::MemoryPermissions::kReadWrite;
    return true;

  case PF_R | PF_X:
    permissions = desktop::MemoryPermissions::kReadExecute;
    return true;

  case PF_R | PF_W | PF_X:
    permissions = desktop::MemoryPermissions::kReadWriteExecute;
    return true;

  default:
    return false;
  }
}

// Maps a window onto a pageset at an address in a reservation; every part of an image is one of
// these.
//
// A wrapper around VmarRef::map, whose address argument comes last so callers can omit it;
// everything here specifies an address. `options` is kVmarImage for the image's own pages, which
// nothing may then write while the process shows them.
void mapAt(desktop::base::VmarRef vmar, uintptr_t address, size_t size,
           desktop::MemoryPermissions permissions, desktop::base::PagesetRef pageset, size_t offset,
           uint32_t options = 0) {
  vmar.map(pageset, size, permissions, desktop::MemoryCache::kWriteBack, offset, address, options);
}

// Whether an image's header describes something loadable. Everything below reads the program
// headers, so this checks that they are where the header says.
bool isLoadable(const Payload &payload, const Elf64_Ehdr *header) {
  if (payload.size < sizeof(Elf64_Ehdr)) {
    desktop::base::logError("The image is too small to carry an ELF header.");
    return false;
  }

  if (memcmp(header->e_ident, ELFMAG, SELFMAG) != 0) {
    desktop::base::logError("The image does not begin with the ELF magic.");
    return false;
  }

  if ((header->e_ident[EI_CLASS] != ELFCLASS64) || (header->e_ident[EI_DATA] != ELFDATA2LSB) ||
      (header->e_ident[EI_VERSION] != EV_CURRENT) || (header->e_machine != kElfMachine)) {
    desktop::base::logError("The image is not a little-endian 64-bit %s ELF.", kElfMachineName);
    return false;
  }

  // Static executables only; dynamically linked images are handled by dynamic.cpp.
  if (header->e_type != ET_EXEC) {
    desktop::base::logError("The image is not a static executable (type %hu).", header->e_type);
    return false;
  }

  if (header->e_phentsize != sizeof(Elf64_Phdr)) {
    desktop::base::logError("The image's program headers are the wrong size (%hu).",
                            header->e_phentsize);
    return false;
  }

  // Arranged so neither comparison can wrap for a header claiming a huge table.
  auto table = static_cast<size_t>(header->e_phnum) * sizeof(Elf64_Phdr);
  if ((header->e_phoff >= payload.size) || (table > payload.size - header->e_phoff)) {
    desktop::base::logError("The image's program headers do not lie within it.");
    return false;
  }

  return true;
}

const Elf64_Phdr *programHeaders(const Payload &payload) {
  auto header = static_cast<const Elf64_Ehdr *>(payload.data);
  return reinterpret_cast<const Elf64_Phdr *>(static_cast<const uint8_t *>(payload.data) +
                                              header->e_phoff);
}

// The page-aligned bounds of everything the image loads. The limit is zero if there is nothing to
// load or a segment has invalid addresses.
bool imageBounds(const Payload &payload, uintptr_t &base, uintptr_t &limit) {
  auto header = static_cast<const Elf64_Ehdr *>(payload.data);
  auto phdrs = programHeaders(payload);

  base = UINTPTR_MAX;
  limit = 0;

  for (Elf64_Half i = 0; i < header->e_phnum; ++i) {
    const auto &phdr = phdrs[i];
    if (phdr.p_type != PT_LOAD) {
      continue;
    }

    if (phdr.p_filesz > phdr.p_memsz) {
      desktop::base::logError("Segment %hu has a larger file size than memory size.", i);
      return false;
    }

    // The file bytes must be in the payload and the addresses must be mappable. Arranged so neither
    // addition can wrap.
    if ((phdr.p_offset > payload.size) || (phdr.p_filesz > payload.size - phdr.p_offset)) {
      desktop::base::logError("Segment %hu does not lie within the image.", i);
      return false;
    }

    // A mapping places whole pageset pages at whole address pages, so both must start at the same
    // page offset. Linkers always arrange this; otherwise the image could only be loaded by
    // copying.
    if ((phdr.p_vaddr % kPageSize) != (phdr.p_offset % kPageSize)) {
      desktop::base::logError("Segment %hu is not page-congruent with its file offset.", i);
      return false;
    }

    auto start = alignDown(phdr.p_vaddr);
    auto end = alignUp(phdr.p_vaddr + phdr.p_memsz);

    base = start < base ? start : base;
    limit = end > limit ? end : limit;
  }

  if (!limit) {
    desktop::base::logError("The image has nothing to load.");
    return false;
  }

  return true;
}

// The page where a writable segment's file content ends, which is part file and part zeroes, so it
// can be mapped neither from the archive nor as anonymous memory.
//
// It gets its own single-page pageset, mapped read-only so the vmarAlloc over the segment makes it
// copy-on-write like the rest. Its contents do not depend on the process, so another process from
// the same image could share it until writing.
void placeTailPage(desktop::base::VmarRef vmar, desktop::ProcessHandle payer, uintptr_t address,
                   const uint8_t *source, size_t used) {
  auto pageset = desktop::base::Pageset::create(kPageSize);
  pageset.charge(payer);
  pageset.alloc(0, kPageSize);

  // A local mapping to fill it through, since a pageset has no address.
  auto scratch = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, kPageSize);
  mapAt(scratch, scratch.start(), kPageSize, desktop::MemoryPermissions::kReadWrite, pageset, 0);

  // The rest of the page stays zero, as the part of the segment past its file content must read.
  memcpy(reinterpret_cast<void *>(scratch.start()), source, used);

  // Read-only, so the vmarAlloc covering the segment can make it copy-on-write. That call refuses a
  // writable mapping, correctly: a private copy of memory another mapping can still write would
  // silently stop reflecting those writes.
  mapAt(vmar, address, kPageSize, desktop::MemoryPermissions::kRead, pageset, 0);

  // Both wrappers are released on return or on any exception. The new process's mapping keeps the
  // pages; releasing the scratch reservation in particular stops this process from writing to a
  // page the new process reads.
}

// A read-only segment: the archive's pages at the image's link addresses, shared without copying.
//
// Copy-on-write instead if `debugged`, as dynamic.cpp's placeObject explains.
void placeSharedSegment(desktop::base::VmarRef vmar, desktop::base::PagesetRef archive,
                        const Payload &payload, const Elf64_Phdr &phdr,
                        desktop::MemoryPermissions permissions, bool debugged) {
  auto start = alignDown(phdr.p_vaddr);
  auto extent = alignUp(phdr.p_vaddr + phdr.p_memsz) - start;

  // A read-only segment whose memory size exceeds its file size would need zero-filled memory,
  // which is not in the archive. Linkers do not emit this; it is refused rather than mapping
  // whatever follows in the archive.
  if (phdr.p_memsz != phdr.p_filesz) {
    desktop::base::logWarning("A read-only segment has memory size %llu but file size %llu.",
                              static_cast<unsigned long long>(phdr.p_memsz),
                              static_cast<unsigned long long>(phdr.p_filesz));
    throw desktop::InvalidFormatException();
  }

  mapAt(vmar, start, extent, permissions, archive, payload.offset + alignDown(phdr.p_offset),
        desktop::kVmarImage);
  if (debugged) {
    vmar.alloc(extent, permissions, start);
  }
}

// A writable segment, in three parts: the whole pages of file content, mapped from the archive; the
// page where the content ends, built above; and the rest, which is empty until touched.
//
// One vmarAlloc covers all of it, making read-only pageset mappings copy-on-write and unmapped
// ranges anonymous zero-filled memory, which matches the file-backed and zero-filled parts of the
// segment.
void placePrivateSegment(desktop::base::VmarRef vmar, desktop::ProcessHandle payer,
                         desktop::base::PagesetRef archive, const Payload &payload,
                         const Elf64_Phdr &phdr, desktop::MemoryPermissions permissions) {
  auto start = alignDown(phdr.p_vaddr);
  auto fileEnd = phdr.p_vaddr + phdr.p_filesz;
  auto whole = alignDown(fileEnd);

  if (whole > start) {
    mapAt(vmar, start, whole - start, desktop::MemoryPermissions::kRead, archive,
          payload.offset + alignDown(phdr.p_offset), desktop::kVmarImage);
  }

  if (fileEnd > whole) {
    auto source =
        static_cast<const uint8_t *>(payload.data) + phdr.p_offset + (whole - phdr.p_vaddr);
    placeTailPage(vmar, payer, whole, source, fileEnd - whole);
  }

  vmar.alloc(alignUp(phdr.p_vaddr + phdr.p_memsz) - start, permissions, start);
}
} // namespace

desktop::base::Vmar placeImage(desktop::base::AddressSpaceRef space, desktop::ProcessHandle payer,
                               const Located &image, Layout &layout, bool debugged) {
  const auto &payload = image.payload;
  auto header = static_cast<const Elf64_Ehdr *>(payload.data);
  if (!isLoadable(payload, header) || !imageBounds(payload, layout.base, layout.limit)) {
    throw desktop::InvalidFormatException();
  }

  if (!header->e_entry || (header->e_entry < layout.base) || (header->e_entry >= layout.limit)) {
    desktop::base::logError("The image's entry point is outside the image.");
    throw desktop::InvalidFormatException();
  }

  layout.entryPoint = header->e_entry;

  // One reservation over the whole image rather than one per segment, since adjacent segments would
  // otherwise need a gap page the linker did not leave.
  //
  // Held here until every segment is placed, so a failure partway releases the addresses rather
  // than leaving the caller with an unreported reservation.
  auto vmar = desktop::base::Vmar::reserve(space, layout.limit - layout.base, layout.base);

  auto phdrs = programHeaders(payload);
  for (Elf64_Half i = 0; i < header->e_phnum; ++i) {
    const auto &phdr = phdrs[i];
    if (phdr.p_type != PT_LOAD) {
      continue;
    }

    desktop::MemoryPermissions permissions;
    if (!permissionsOf(phdr.p_flags, permissions)) {
      desktop::base::logError("Segment %hu has unmappable permissions (%x).", i, phdr.p_flags);
      throw desktop::InvalidFormatException();
    }

    if (phdr.p_flags & PF_W) {
      placePrivateSegment(vmar, payer, image.pages, payload, phdr, permissions);
    } else {
      placeSharedSegment(vmar, image.pages, payload, phdr, permissions, debugged);
    }

    desktop::base::logDebug("  Segment %hu: %llx +%llx (%llx in file), flags %x, %s.", i,
                            static_cast<unsigned long long>(phdr.p_vaddr),
                            static_cast<unsigned long long>(phdr.p_memsz),
                            static_cast<unsigned long long>(phdr.p_filesz), phdr.p_flags,
                            (phdr.p_flags & PF_W) ? "copy-on-write" : "shared with the image");
  }

  return vmar;
}

desktop::base::Vmar buildStack(desktop::base::AddressSpaceRef space, desktop::ProcessHandle payer,
                               const Payload &payload, const Layout &layout, const char *name,
                               const char *path, const std::vector<std::string> &arguments,
                               const std::vector<std::string> &environment,
                               const Bootstrap &handles, uintptr_t &stackTop) {
  // System V auxiliary vector tags, fixed by the ABI; the C library's <elf.h> uses the same values.
  constexpr uintptr_t kAuxNull = 0;
  constexpr uintptr_t kAuxPageSize = 6;
  constexpr uintptr_t kAuxEntry = 9;
  constexpr uintptr_t kAuxHardwareCapabilities = 16;
  constexpr uintptr_t kAuxSecure = 23;
  constexpr uintptr_t kAuxRandom = 25;
  constexpr uintptr_t kAuxHardwareCapabilities2 = 26;
  constexpr uintptr_t kAuxExecFn = 31;

  // The bytes AT_RANDOM points to. The C library seeds its stack guard from them; the size is fixed
  // by the ABI.
  constexpr size_t kRandomSize = 16;

  // The image and program-header table have already been validated by placeImage
  // or the dynamic loader. Only the executable's request sets its initial stack.
  size_t stackSize = kStackSize;
  auto header = static_cast<const Elf64_Ehdr *>(payload.data);
  auto phdrs = programHeaders(payload);
  bool foundStack = false;
  for (Elf64_Half i = 0; i < header->e_phnum; ++i) {
    if (phdrs[i].p_type != PT_GNU_STACK)
      continue;
    constexpr size_t kMaximumStackSize = 64 * 1024 * 1024;
    if (foundStack || phdrs[i].p_memsz > kMaximumStackSize) {
      throw desktop::InvalidFormatException();
    }
    foundStack = true;
    if (phdrs[i].p_memsz > stackSize)
      stackSize = alignUp(phdrs[i].p_memsz);
  }

  // The stack's location in the new process. The image does not specify one, so the address space
  // chooses.
  auto vmar = desktop::base::Vmar::reserve(space, stackSize);
  auto start = vmar.start();

  // Named in the kernel's fault reports, so a fault here says it was the first thread's stack.
  // Later threads' stacks are in a reservation of their own; see desktop::base::stackVmar.
  vmar.label("stack", 5, start);

  auto pageset = desktop::base::Pageset::create(stackSize);
  pageset.charge(payer);
  pageset.alloc(0, stackSize);

  // The same pages mapped locally, since there is no way to write into another address space.
  auto scratchVmar = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, stackSize);
  auto scratch = scratchVmar.start();
  mapAt(scratchVmar, scratch, stackSize, desktop::MemoryPermissions::kReadWrite, pageset, 0);

  // Every byte below has two addresses: where the process will read it, which goes into the
  // vectors, and where this process writes it.
  auto top = start + stackSize;
  auto write = [&](uintptr_t address) {
    return reinterpret_cast<void *>(scratch + (address - start));
  };

  auto pushBytes = [&](const void *data, size_t size) {
    if ((top < start) || (size > top - start)) {
      throw desktop::OutOfMemoryException();
    }
    top -= size;
    memcpy(write(top), data, size);
    return top;
  };

  // The strings the vectors point to go first, at the top, so their addresses are known when the
  // vectors are written.
  //
  // Entropy is read without waiting for entropy. The Loader starts the drivers, so on a machine
  // where only a driver can seed the generator, waiting would never end; those programs get zeroes
  // instead.
  uint8_t seed[kRandomSize] = {};
  (void)desktop::base::randomRead(seed, sizeof(seed), 0);
  auto randomAddress = pushBytes(seed, sizeof(seed));
  auto nameAddress = pushBytes(name, strlen(name) + 1);
  auto pathAddress = pushBytes(path, strlen(path) + 1);

  // Word aligned, since the process reads it in place and clears entries as they are taken.
  uintptr_t startupAddress = 0;
  if (!handles.startup.empty()) {
    top &= ~uintptr_t{alignof(desktop::base::StartupHandleEntry) - 1};
    startupAddress = pushBytes(handles.startup.data(),
                               handles.startup.size() * sizeof(desktop::base::StartupHandleEntry));
  }

  std::vector<uintptr_t> environmentAddresses(environment.size());
  for (size_t i = environment.size(); i; --i) {
    const auto &entry = environment[i - 1];
    environmentAddresses[i - 1] = pushBytes(entry.c_str(), entry.size() + 1);
  }

  std::vector<uintptr_t> argumentAddresses;
  if (arguments.empty()) {
    argumentAddresses.push_back(nameAddress);
  } else {
    argumentAddresses.resize(arguments.size());
    for (size_t i = arguments.size(); i; --i) {
      const auto &argument = arguments[i - 1];
      argumentAddresses[i - 1] = pushBytes(argument.c_str(), argument.size() + 1);
    }
  }

  // A statically linked image finds its program headers through __ehdr_start, so AT_PHDR and
  // similar entries are for the program's own use, except the handles at the end, which are what
  // this process was given and are readable no other way. AT_HWCAP and AT_HWCAP2 are what the
  // kernel gave the Loader, since a program on aarch64 cannot read the ID registers they come from.
  //
  // A handle not given is written as zero rather than omitted; readers treat a zero tag and an
  // absent tag the same, and one layout is simpler.
  const uintptr_t auxiliary[][2] = {
      {kAuxPageSize, kPageSize},
      {kAuxEntry, layout.entryPoint},
      {kAuxHardwareCapabilities, desktop::base::hardwareCapabilities()},
      {kAuxHardwareCapabilities2, desktop::base::hardwareCapabilities2()},
      {kAuxSecure, 0},
      {kAuxRandom, randomAddress},
      {kAuxExecFn, pathAddress},
      {desktop::base::kAuxBootstrap, static_cast<uintptr_t>(handles.serviceRegistry)},
      {desktop::base::kAuxProvider, static_cast<uintptr_t>(handles.provider)},
      {desktop::base::kAuxModules, static_cast<uintptr_t>(handles.modules)},
      {desktop::base::kAuxImage, static_cast<uintptr_t>(handles.image)},
      {desktop::base::kAuxSystem, static_cast<uintptr_t>(handles.system)},
      {desktop::base::kAuxStandardIn, static_cast<uintptr_t>(handles.standardIn)},
      {desktop::base::kAuxStandardOut, static_cast<uintptr_t>(handles.standardOut)},
      {desktop::base::kAuxStandardError, static_cast<uintptr_t>(handles.standardError)},
      {desktop::base::kAuxStandardInRing, static_cast<uintptr_t>(handles.rings[0])},
      {desktop::base::kAuxStandardOutRing, static_cast<uintptr_t>(handles.rings[1])},
      {desktop::base::kAuxStandardErrorRing, static_cast<uintptr_t>(handles.rings[2])},
      {desktop::base::kAuxStandardInRingEvent, static_cast<uintptr_t>(handles.ringEvents[0])},
      {desktop::base::kAuxStandardOutRingEvent, static_cast<uintptr_t>(handles.ringEvents[1])},
      {desktop::base::kAuxStandardErrorRingEvent, static_cast<uintptr_t>(handles.ringEvents[2])},
      {desktop::base::kAuxStartupHandles, startupAddress},
      {desktop::base::kAuxStartupHandleCount, handles.startup.size()},
      {desktop::base::kAuxStack, start},
      {desktop::base::kAuxStackSize, stackSize},
      {kAuxNull, 0},
  };

  // Everything below is machine words. The whole block is sized first so alignment is applied once,
  // at the bottom: the ABI requires a 16-byte-aligned stack pointer at entry.
  size_t words = 1                                 // The argument count.
                 + argumentAddresses.size()        // The argument pointers.
                 + 1                               // The argument vector's terminator.
                 + environmentAddresses.size() + 1 // The environment vector's terminator.
                 + sizeof(auxiliary) / sizeof(uintptr_t);

  if ((top - start) < words * sizeof(uintptr_t)) {
    throw desktop::OutOfMemoryException();
  }

  // An odd number of words would leave the stack pointer 8 bytes past a 16-byte boundary.
  top = (top - words * sizeof(uintptr_t)) & ~uintptr_t{15};
  stackTop = top;

  auto block = static_cast<uintptr_t *>(write(top));
  *block++ = argumentAddresses.size();
  for (auto address : argumentAddresses) {
    *block++ = address;
  }
  *block++ = 0;

  for (auto address : environmentAddresses) {
    *block++ = address;
  }
  *block++ = 0;

  for (const auto &entry : auxiliary) {
    *block++ = entry[0];
    *block++ = entry[1];
  }

  // Mapped into the new process at the reserved addresses.
  mapAt(vmar, start, stackSize, desktop::MemoryPermissions::kReadWrite, pageset, 0);

  // The pageset and scratch reservation are released on return, removing this process's access to
  // the stack; otherwise the loader could write to the stack of every process it started.
  return vmar;
}
} // namespace desktop::loader
