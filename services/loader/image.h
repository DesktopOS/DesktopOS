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
#include <desktop/boot_archive.h>
#include <elf.h>
#include <machine.h>
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

namespace loader {

// The page size everything here is aligned to. Not asked of the system, because it is also the
// maximum page size the images were linked with -- see program_load_address in the top-level
// meson.build
// -- and a loader that used a larger one would map two segments onto one page.
inline constexpr size_t kPageSize = 0x1000;

// How much stack a process starts with. This is deliberately larger than the kernel's bootstrap
// stack: a real application has ordinary call chains and zsh has individual command-lookup frames
// close to 32 KiB, so the bootstrap-sized eight pages are not a usable process stack.
inline constexpr size_t kStackSize = 256 * kPageSize;

// One file in the boot archive, using the shared reader's validated view directly. It is also what
// a file reached through the namespace is described by, the three fields a loader needs of one --
// where its bytes are readable, how many there are, and where they begin in the pageset holding
// them -- being the same either way.
using Payload = desktop::BootArchive::File;

// One image and the pages it lives in.
//
// The pageset is what the read-execute segments become windows onto, so a process built from an
// image shares its text with every other process built from the same one. For the archive that is
// one pageset holding every file; for the namespace it is one pageset per file, which is what a
// file is. Nothing above this line has to know which.
struct Located {
  Payload payload;
  desktop::base::PagesetRef pages;
};

// Where the loader finds an image by name.
//
// Two of them. The archive is a single mapping holding every file the system booted with, so
// finding one in it is arithmetic. The namespace is a directory somebody walked and mapped, so
// finding one there is a lookup in what was mapped -- and it is mapped in advance, before a graph
// is resolved, because resolving one is not something that can wait for a message.
class Source {
public:
  virtual ~Source() = default;

  // The object called `name`, or false for a name this source does not hold. A soname is the whole
  // of what a DT_NEEDED says, so this is asked nothing else.
  virtual bool find(const std::string &name, Located &into) const = 0;

  // What to call this source when saying a name was not in it.
  virtual const char *describe() const = 0;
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
  uint64_t system = 0;

  // The streams the process reads and prints through, or zero for one that was given none and will
  // open the console itself.
  uint64_t standardIn = 0;
  uint64_t standardOut = 0;
  uint64_t standardError = 0;

  // Where the table describing the objects the process is made of was placed, for a program that is
  // made of more than one. Zero for a statically linked program, which is made of itself.
  uint64_t modules = 0;
};

// Places an image's loadable segments in an address space, which is not this process's.
//
// The read-only and read-execute segments become mappings of the pageset the image lives in, so the
// bytes are never copied and every process built from the same image shares them. The writable ones
// become mappings of it that vmarAlloc turns copy-on-write, so a process writing to its own data is
// the thing that gives it a page of its own.
//
// What comes back is the reservation the image was placed in, which the caller holds for as long as
// the process does -- a reservation lives exactly as long as a handle names it, so dropping this is
// releasing the image.
//
// Raises on anything that stops the image being placed, and places nothing when it does: the
// reservation is only handed over once every segment is in it.
desktop::base::Vmar placeImage(desktop::base::AddressSpaceRef space, const Located &image,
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
                               const char *name, const std::vector<std::string> &arguments,
                               const std::vector<std::string> &environment,
                               const Bootstrap &handles, uintptr_t &stackTop);
} // namespace loader
