/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Program images
 *   Desktop Loader
 **********************************************************/
#include "image.h"

#include <base/handle.h>
#include <base/module.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/vmar.h>
#include <desktop/types.h>
#include <elf.h>
#include <stdio.h>
#include <string.h>

namespace loader {
namespace {

using desktop::SystemCallError;

// The part of the boot archive format a reader needs. tools/mkbootarchive.py writes it and is the
// authoritative description; it is fixed and little-endian so that one parser serves every machine.
struct ArchiveHeader {
  char magic[8];
  uint32_t version;

  // Both are lower bounds rather than sizeof: a later version may append fields, so a reader steps
  // by these.
  uint32_t headerSize;
  uint32_t entrySize;

  uint32_t entryCount;
  uint32_t payloadAlignment;
  uint32_t reserved;
  uint64_t archiveSize;
} __attribute__((packed, aligned(8)));

struct ArchiveEntry {
  char name[64];
  uint64_t offset;
  uint64_t size;
} __attribute__((packed, aligned(8)));

uintptr_t alignDown(uintptr_t value) { return value & ~(kPageSize - 1); }
uintptr_t alignUp(uintptr_t value) { return alignDown(value + kPageSize - 1); }

bool failed(SystemCallError error) { return error != SystemCallError::kSuccess; }

// What a segment's flags say a mapping of it may be reached with. Only the combinations
// MemoryPermissions names, which is every combination a linker emits.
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

// A window onto a pageset, placed at an address in a reservation. Everything an image is built out
// of is one of these; what differs between the cases is which pageset and how it may be reached.
SystemCallError mapAt(desktop::VmarHandle vmar, uintptr_t address, size_t size,
                      desktop::MemoryPermissions permissions, desktop::PagesetHandle pageset,
                      size_t offset) {
  desktop::VmarMapRequest request{};
  request.vmar = vmar;
  request.requestedStart = address;
  request.size = size;
  request.protection = static_cast<long>(permissions);
  request.cacheAttributes = static_cast<long>(desktop::MemoryCache::kWriteBack);
  request.pageset = pageset;
  request.pagesetOffset = offset;

  uintptr_t placed = 0;
  return desktop::base::vmarMap(&request, &placed);
}

// Whether an image's header describes something this can load at all. Everything below reads the
// program headers, so what this settles is that there are program headers where the header says.
bool isLoadable(const Payload &payload, const Elf64_Ehdr *header) {
  if (payload.size < sizeof(Elf64_Ehdr)) {
    printf("The image is too small to carry an ELF header.\n");
    return false;
  }

  if (memcmp(header->e_ident, ELFMAG, SELFMAG)) {
    printf("The image does not begin with the ELF magic.\n");
    return false;
  }

  if ((header->e_ident[EI_CLASS] != ELFCLASS64) || (header->e_ident[EI_DATA] != ELFDATA2LSB) ||
      (header->e_ident[EI_VERSION] != EV_CURRENT) || (header->e_machine != EM_X86_64)) {
    printf("The image is not a little-endian 64-bit x86 one.\n");
    return false;
  }

  // Static images only, which is what a program is until there is a dynamic loader. A PT_INTERP
  // image would name one, and there is nothing yet to be named.
  if (header->e_type != ET_EXEC) {
    printf("The image is not a static executable (type %hu).\n", header->e_type);
    return false;
  }

  if (header->e_phentsize != sizeof(Elf64_Phdr)) {
    printf("The image's program headers are the wrong size (%hu).\n", header->e_phentsize);
    return false;
  }

  // Arranged so that neither comparison can wrap, which a header claiming an enormous table would
  // otherwise do.
  auto table = static_cast<size_t>(header->e_phnum) * sizeof(Elf64_Phdr);
  if ((header->e_phoff >= payload.size) || (table > payload.size - header->e_phoff)) {
    printf("The image's program headers do not lie within it.\n");
    return false;
  }

  return true;
}

const Elf64_Phdr *programHeaders(const Payload &payload) {
  auto header = static_cast<const Elf64_Ehdr *>(payload.base);
  return reinterpret_cast<const Elf64_Phdr *>(static_cast<const uint8_t *>(payload.base) +
                                              header->e_phoff);
}

// The bounds of everything the image loads, page aligned. Zero for the limit when there is nothing
// to load or when a segment is not somewhere it could go.
bool imageBounds(const Payload &payload, uintptr_t &base, uintptr_t &limit) {
  auto header = static_cast<const Elf64_Ehdr *>(payload.base);
  auto phdrs = programHeaders(payload);

  base = UINTPTR_MAX;
  limit = 0;

  for (Elf64_Half i = 0; i < header->e_phnum; ++i) {
    const auto &phdr = phdrs[i];
    if (phdr.p_type != PT_LOAD) {
      continue;
    }

    if (phdr.p_filesz > phdr.p_memsz) {
      printf("Segment %hu claims more of the file than it has memory for.\n", i);
      return false;
    }

    // The file bytes have to be in the payload, and the addresses have to be somewhere a mapping
    // could go. Arranged so that neither addition can wrap.
    if ((phdr.p_offset > payload.size) || (phdr.p_filesz > payload.size - phdr.p_offset)) {
      printf("Segment %hu does not lie within the image.\n", i);
      return false;
    }

    // A mapping shows a whole page of a pageset at a whole page of addresses, so the two have to
    // begin at the same distance into one. Every linker arranges this; one that did not would leave
    // an image that could only be loaded by copying it.
    if ((phdr.p_vaddr % kPageSize) != (phdr.p_offset % kPageSize)) {
      printf("Segment %hu is not congruent with its place in the file.\n", i);
      return false;
    }

    auto start = alignDown(phdr.p_vaddr);
    auto end = alignUp(phdr.p_vaddr + phdr.p_memsz);

    base = start < base ? start : base;
    limit = end > limit ? end : limit;
  }

  if (!limit) {
    printf("The image has nothing to load.\n");
    return false;
  }

  return true;
}

// The page a writable segment's file content ends in, which is part file and part zeroes and so can
// come from neither the archive nor from nothing.
//
// It becomes a pageset of its own holding that one page made up, mapped read-only so that the
// vmarAlloc over the segment can turn it copy-on-write like the rest. One page per image rather
// than per process: what it holds does not depend on which process is being built, so a second
// process from the same image would share it until it wrote.
SystemCallError placeTailPage(desktop::VmarHandle vmar, uintptr_t address, const uint8_t *source,
                              size_t used) {
  desktop::PagesetHandle pageset;
  auto error = desktop::base::pagesetCreate(kPageSize, &pageset);
  if (failed(error)) {
    return error;
  }

  error = desktop::base::pagesetAlloc(pageset, 0, kPageSize);

  // Somewhere in this process to fill it from, since a pageset is pages and not addresses.
  uintptr_t scratch = 0;
  desktop::VmarHandle scratchVmar;
  if (!failed(error)) {
    error = desktop::base::vmarReserve(desktop::kCurrentAddressSpace, kPageSize, &scratch,
                                       &scratchVmar);
  }

  if (!failed(error)) {
    error =
        mapAt(scratchVmar, scratch, kPageSize, desktop::MemoryPermissions::kReadWrite, pageset, 0);
  }

  if (!failed(error)) {
    // The rest of the page stays as the pageset produced it, which is zero -- and is exactly what
    // the part of the segment past its file content has to read as.
    memcpy(reinterpret_cast<void *>(scratch), source, used);

    // Read-only, so that the vmarAlloc covering the segment can make it copy-on-write. A writable
    // mapping is refused there, and rightly: a private copy of something else can still write to
    // would quietly stop showing those writes.
    error = mapAt(vmar, address, kPageSize, desktop::MemoryPermissions::kRead, pageset, 0);
  }

  // The mapping in the new process holds the pages, so what is closed here is only this process's
  // way of naming them. Both go: the scratch mapping would otherwise let this process write to a
  // page a process it built is reading.
  if (scratchVmar.isValid()) {
    desktop::base::handleClose(scratchVmar);
  }

  desktop::base::handleClose(pageset);
  return error;
}

// A segment nothing writes: the archive's own pages, at the addresses the image was linked for.
// Nothing is copied and nothing is private, which is what read-only memory can afford to be.
SystemCallError placeSharedSegment(desktop::VmarHandle vmar, desktop::PagesetHandle archive,
                                   const Payload &payload, const Elf64_Phdr &phdr,
                                   desktop::MemoryPermissions permissions) {
  auto start = alignDown(phdr.p_vaddr);
  auto extent = alignUp(phdr.p_vaddr + phdr.p_memsz) - start;

  // A read-only segment with more memory than file is one whose remainder would have to be zeroes,
  // and zeroes are not in the archive to be mapped. Nothing emits one; refusing says so rather than
  // mapping whatever the archive packed next.
  if (phdr.p_memsz != phdr.p_filesz) {
    printf("A read-only segment has %llu bytes of memory for %llu of file.\n",
           static_cast<unsigned long long>(phdr.p_memsz),
           static_cast<unsigned long long>(phdr.p_filesz));
    return SystemCallError::kBadFormat;
  }

  return mapAt(vmar, start, extent, permissions, archive,
               payload.offset + alignDown(phdr.p_offset));
}

// A segment the process writes to. Three pieces: the whole pages of file content, mapped from the
// archive; the page its content ends in, made up above; and everything past that, which is nothing
// at all until it is touched.
//
// One vmarAlloc covers all of it. Where it finds a read-only mapping of a pageset it makes the
// addresses copy-on-write, and where it finds nothing it makes them anonymous zeroes -- which is
// exactly the difference between the part of the segment the file describes and the part it does
// not.
SystemCallError placePrivateSegment(desktop::VmarHandle vmar, desktop::PagesetHandle archive,
                                    const Payload &payload, const Elf64_Phdr &phdr) {
  auto start = alignDown(phdr.p_vaddr);
  auto fileEnd = phdr.p_vaddr + phdr.p_filesz;
  auto whole = alignDown(fileEnd);
  auto error = SystemCallError::kSuccess;

  if (whole > start) {
    error = mapAt(vmar, start, whole - start, desktop::MemoryPermissions::kRead, archive,
                  payload.offset + alignDown(phdr.p_offset));
    if (failed(error)) {
      return error;
    }
  }

  if (fileEnd > whole) {
    auto source =
        static_cast<const uint8_t *>(payload.base) + phdr.p_offset + (whole - phdr.p_vaddr);
    error = placeTailPage(vmar, whole, source, fileEnd - whole);
    if (failed(error)) {
      return error;
    }
  }

  uintptr_t placed = 0;
  return desktop::base::vmarAlloc(vmar, start, alignUp(phdr.p_vaddr + phdr.p_memsz) - start,
                                  &placed);
}
} // namespace

bool eachPayload(const void *archive, size_t archiveSize,
                 const std::function<void(const char *, const Payload &)> &visit) {
  if (archiveSize < sizeof(ArchiveHeader)) {
    return false;
  }

  auto base = static_cast<const uint8_t *>(archive);
  auto header = static_cast<const ArchiveHeader *>(archive);

  if (memcmp(header->magic, "DTOPARCH", sizeof(header->magic)) || (header->version != 1) ||
      (header->entrySize < sizeof(ArchiveEntry))) {
    return false;
  }

  for (uint32_t i = 0; i < header->entryCount; ++i) {
    // Stepped by the sizes the header gave rather than by sizeof, so that a later version that
    // appended a field is still read correctly by this.
    auto entry = reinterpret_cast<const ArchiveEntry *>(base + header->headerSize +
                                                        static_cast<size_t>(i) * header->entrySize);

    // Arranged so that the addition cannot wrap. One entry that does not fit makes the archive
    // untrustworthy rather than that one file unreadable, because what said where it was is the
    // same table that says where every other one is.
    if ((entry->offset > archiveSize) || (entry->size > archiveSize - entry->offset)) {
      return false;
    }

    Payload payload{base + entry->offset, entry->offset, entry->size};
    visit(entry->name, payload);
  }

  return true;
}

bool findPayload(const void *archive, size_t archiveSize, const char *name, Payload &payload) {
  auto found = false;

  // Every entry rather than stopping at the match, which costs a handful of string compares on an
  // archive of five files and keeps one walk of the format rather than two.
  eachPayload(archive, archiveSize, [&](const char *entry, const Payload &each) {
    if (!found && !strcmp(entry, name)) {
      payload = each;
      found = true;
    }
  });

  return found;
}

SystemCallError placeImage(desktop::AddressSpaceHandle space, desktop::PagesetHandle archive,
                           const Payload &payload, Layout &layout, desktop::VmarHandle &vmar) {
  auto header = static_cast<const Elf64_Ehdr *>(payload.base);
  if (!isLoadable(payload, header) || !imageBounds(payload, layout.base, layout.limit)) {
    return SystemCallError::kBadFormat;
  }

  if (!header->e_entry || (header->e_entry < layout.base) || (header->e_entry >= layout.limit)) {
    printf("The image's entry point is not inside it.\n");
    return SystemCallError::kBadFormat;
  }

  layout.entryPoint = header->e_entry;

  // One reservation over the whole image rather than one per segment. Adjacent segments would
  // otherwise need a page of nothing between them, which the linker did not leave.
  auto start = layout.base;
  auto error = desktop::base::vmarReserve(space, layout.limit - layout.base, &start, &vmar);
  if (failed(error)) {
    printf("Reserving %llx-%llx for the image failed with %ld.\n",
           static_cast<unsigned long long>(layout.base),
           static_cast<unsigned long long>(layout.limit), static_cast<long>(error));
    return error;
  }

  auto phdrs = programHeaders(payload);
  for (Elf64_Half i = 0; i < header->e_phnum; ++i) {
    const auto &phdr = phdrs[i];
    if (phdr.p_type != PT_LOAD) {
      continue;
    }

    desktop::MemoryPermissions permissions;
    if (!permissionsOf(phdr.p_flags, permissions)) {
      printf("Segment %hu has permissions nothing can be mapped with (%x).\n", i, phdr.p_flags);
      return SystemCallError::kBadFormat;
    }

    error = (phdr.p_flags & PF_W) ? placePrivateSegment(vmar, archive, payload, phdr)
                                  : placeSharedSegment(vmar, archive, payload, phdr, permissions);

    if (failed(error)) {
      printf("Placing segment %hu failed with %ld.\n", i, static_cast<long>(error));
      return error;
    }

    printf("  Segment %hu: %llx +%llx (%llx in file), flags %x, %s.\n", i,
           static_cast<unsigned long long>(phdr.p_vaddr),
           static_cast<unsigned long long>(phdr.p_memsz),
           static_cast<unsigned long long>(phdr.p_filesz), phdr.p_flags,
           (phdr.p_flags & PF_W) ? "copy-on-write" : "shared with the archive");
  }

  return SystemCallError::kSuccess;
}

SystemCallError buildStack(desktop::AddressSpaceHandle space, const Layout &layout,
                           const char *name, const Bootstrap &handles, uintptr_t &stackTop,
                           desktop::VmarHandle &vmar) {
  // Auxiliary vector tags. These are the System V ones, whose values are fixed by the ABI; the C
  // library reads them from its own <elf.h> and the numbers agree.
  constexpr uintptr_t kAuxNull = 0;
  constexpr uintptr_t kAuxPageSize = 6;
  constexpr uintptr_t kAuxEntry = 9;
  constexpr uintptr_t kAuxSecure = 23;
  constexpr uintptr_t kAuxRandom = 25;
  constexpr uintptr_t kAuxExecFn = 31;

  // What AT_RANDOM points at. The C library seeds its stack guard from these bytes, so the size is
  // fixed by the ABI even though nothing here is random yet.
  constexpr size_t kRandomSize = 16;

  // Where the stack goes in the new process. Nowhere in particular: a stack is the one thing an
  // image says nothing about, so this is the arena's to place.
  uintptr_t start = 0;
  auto error = desktop::base::vmarReserve(space, kStackSize, &start, &vmar);
  if (failed(error)) {
    return error;
  }

  desktop::PagesetHandle pageset;
  error = desktop::base::pagesetCreate(kStackSize, &pageset);
  if (failed(error)) {
    return error;
  }

  error = desktop::base::pagesetAlloc(pageset, 0, kStackSize);

  // The same pages, reached from here, because there is no way to write into another address space
  // and this is what there is instead.
  uintptr_t scratch = 0;
  desktop::VmarHandle scratchVmar;
  if (!failed(error)) {
    error = desktop::base::vmarReserve(desktop::kCurrentAddressSpace, kStackSize, &scratch,
                                       &scratchVmar);
  }

  if (!failed(error)) {
    error =
        mapAt(scratchVmar, scratch, kStackSize, desktop::MemoryPermissions::kReadWrite, pageset, 0);
  }

  if (failed(error)) {
    if (scratchVmar.isValid()) {
      desktop::base::handleClose(scratchVmar);
    }

    desktop::base::handleClose(pageset);
    return error;
  }

  // Two addresses for every byte from here down: the one it will be read at, which is what goes
  // into the vectors, and the one it is written at, which is this process's view of the same page.
  auto top = start + kStackSize;
  auto write = [&](uintptr_t address) {
    return reinterpret_cast<void *>(scratch + (address - start));
  };

  auto pushBytes = [&](const void *data, size_t size) {
    top -= size;
    memcpy(write(top), data, size);
    return top;
  };

  // Everything the vectors point at first, at the very top, so that the addresses are known before
  // the vectors that carry them are written.
  const uint8_t seed[kRandomSize] = {};
  auto randomAddress = pushBytes(seed, sizeof(seed));
  auto nameAddress = pushBytes(name, strlen(name) + 1);

  // A statically linked image finds its own program headers through __ehdr_start and does not need
  // AT_PHDR, so what is here is what a program reads for its own sake rather than what the C
  // library needs in order to start -- except for the handles at the end, which are the whole of
  // what this process was given and are readable no other way.
  //
  // A handle it was not given is written as zero rather than left out. The tag being there and
  // empty and the tag being absent mean the same thing to a reader, and one shape is easier to
  // write than two.
  const uintptr_t auxiliary[][2] = {
      {kAuxPageSize, kPageSize},
      {kAuxEntry, layout.entryPoint},
      {kAuxSecure, 0},
      {kAuxRandom, randomAddress},
      {kAuxExecFn, nameAddress},
      {desktop::base::kAuxBootstrap, static_cast<uintptr_t>(handles.serviceRegistry)},
      {desktop::base::kAuxProvider, static_cast<uintptr_t>(handles.provider)},
      {desktop::base::kAuxModules, static_cast<uintptr_t>(handles.modules)},
      {kAuxNull, 0},
  };

  // Everything from here down is machine words. Size the whole block first so that the alignment is
  // applied once, to the bottom: the ABI wants the entry point to see a sixteen byte aligned stack
  // pointer, and padding after the fact would move it.
  size_t words = 1   // The argument count.
                 + 1 // The one argument.
                 + 1 // The argument vector's terminator.
                 + 1 // The empty environment's terminator.
                 + sizeof(auxiliary) / sizeof(uintptr_t);

  // An odd number of words would leave the stack pointer eight past a multiple of sixteen.
  top = (top - words * sizeof(uintptr_t)) & ~uintptr_t{15};
  stackTop = top;

  auto block = static_cast<uintptr_t *>(write(top));
  *block++ = 1;
  *block++ = nameAddress;
  *block++ = 0;

  // No environment yet. The terminating null still has to be there: the C library reads until it
  // finds one and then expects the auxiliary vector immediately after.
  *block++ = 0;

  for (const auto &entry : auxiliary) {
    *block++ = entry[0];
    *block++ = entry[1];
  }

  // Into the process being built, at the addresses reserved for it above.
  error = mapAt(vmar, start, kStackSize, desktop::MemoryPermissions::kReadWrite, pageset, 0);

  // This process stops being able to reach the stack it just wrote. Leaving the mapping would leave
  // a loader that can scribble on the stack of everything it has ever started.
  desktop::base::handleClose(scratchVmar);
  desktop::base::handleClose(pageset);
  return error;
}
} // namespace loader
