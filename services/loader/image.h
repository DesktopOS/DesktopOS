/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Program images
 *   Desktop Loader
 **********************************************************/
#pragma once
#include <base/pageset.h>
#include <base/system/handle.h>
#include <base/vmar.h>
#include <elf.h>
#include <functional>
#include <machine.h>
#include <stddef.h>
#include <stdint.h>

namespace loader {

// The page size everything here is aligned to. Not asked of the system, because it is also the
// maximum page size the images were linked with -- see program_load_address in the top-level
// meson.build
// -- and a loader that used a larger one would map two segments onto one page.
inline constexpr size_t kPageSize = 0x1000;

// How much stack a process starts with. The same as the kernel gives the one process it starts, and
// for the same reason: it is what the C library needs before it can place anything of its own.
inline constexpr size_t kStackSize = 8 * kPageSize;

// One file in the boot archive: where its bytes are in the archive's pageset, and where they are in
// this process, which has the archive mapped in order to read them.
struct Payload {
  const void *base;
  size_t offset;
  size_t size;
};

// Where an image ended up. The entry point and the stack pointer are what a thread is created with;
// the bounds are for saying what was done.
struct Layout {
  uintptr_t entryPoint;
  uintptr_t base;
  uintptr_t limit;
};

// The handles a process is created holding, as the process itself names them -- which is what
// processCreate reported when it put them there, and means nothing in the loader's own table.
//
// A struct rather than parameters because this is the whole of what a program is given, and a
// manifest that comes to grant something more should add a field here rather than an argument to
// everything between here and the stack it is written on.
//
// Zero is a handle a process was not given. Every program has a service registry; only a program
// some manifest declared has a provider, that being the channel its callers arrive on.
struct Bootstrap {
  uint64_t serviceRegistry = 0;
  uint64_t provider = 0;

  // Where the table describing the objects the process is made of was placed, for a program that is
  // made of more than one. Zero for a statically linked program, which is made of itself.
  uint64_t modules = 0;
};

// Finds a file in a mapped boot archive. False if the archive carries no such name.
//
// The format is tools/mkbootarchive.py's, which is the authoritative description of it.
bool findPayload(const void *archive, size_t archiveSize, const char *name, Payload &payload);

// Every file in a mapped boot archive, in the order it was packed. False if the archive is not one.
//
// The visitor is given each name and payload. Enumeration rather than lookup because the manifests
// are found by what they are called rather than by being listed somewhere: adding a service is
// adding a file, and something has to go and look.
bool eachPayload(const void *archive, size_t archiveSize,
                 const std::function<void(const char *, const Payload &)> &visit);

// Places an image's loadable segments in an address space, which is not this process's.
//
// The read-only and read-execute segments become mappings of the archive itself, so the bytes are
// never copied and every process built from the same image shares them. The writable ones become
// mappings of it that vmarAlloc turns copy-on-write, so a process writing to its own data is the
// thing that gives it a page of its own.
//
// `archive` names the pageset the payload lives in. What comes back is the reservation the image
// was placed in, which the caller holds for as long as the process does -- a reservation lives
// exactly as long as a handle names it, so dropping this is releasing the image.
//
// Raises on anything that stops the image being placed, and places nothing when it does: the
// reservation is only handed over once every segment is in it.
desktop::base::Vmar placeImage(desktop::base::AddressSpaceRef space,
                               desktop::base::PagesetRef archive, const Payload &payload,
                               Layout &layout);

// Builds the initial stack of a process and returns the reservation holding it, with `stackTop`
// receiving the stack pointer its first thread begins with.
//
// The System V layout, which is what the C library reads on the way to main: the argument count,
// the argument pointers, a null, the environment pointers, a null, then tag and value pairs ending
// in AT_NULL, with the strings they point at above all of it.
//
// The addresses written into it are the new process's, and the bytes are written through a mapping
// of the same pages in this one -- there being no way to write into another address space directly,
// and no reason to want one.
desktop::base::Vmar buildStack(desktop::base::AddressSpaceRef space, const Layout &layout,
                               const char *name, const Bootstrap &handles, uintptr_t &stackTop);
} // namespace loader
