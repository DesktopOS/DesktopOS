/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Program images
 *   Desktop Loader
 **********************************************************/
#pragma once
#include <base/pageset.h>
#include <base/process.h>
#include <base/system/handle.h>
#include <base/vmar.h>
#include <desktop/boot_archive.h>
#include <elf.h>
#include <machine.h>
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

namespace desktop::loader {

// The page size everything here is aligned to. Not queried from the system, since it is also the
// maximum page size the images were linked with (`-z max-page-size` in the top-level meson.build);
// a loader using a larger one would map two segments onto one page.
inline constexpr size_t kPageSize = 0x1000;

// The minimum initial stack size. Executables can request more with PT_GNU_STACK;
// see buildStack and library/loader.md.
inline constexpr size_t kStackSize = 256 * kPageSize;

// One file in the boot archive, using the shared reader's validated view. Files reached through the
// namespace use the same type, since a loader needs the same three fields from either: where the
// bytes are readable, how many there are, and their offset in the pageset holding them.
using Payload = desktop::BootArchive::File;

// One image and the pageset holding it.
//
// Read-execute segments are windows onto the pageset, so processes built from the same image share
// their text. For the archive, one pageset holds every file; for the namespace, each file has its
// own. Code using this does not need to know which.
struct Located {
  Payload payload;
  desktop::base::PagesetRef pages;

  // Whether the file can never change: the boot archive's, and the sealed system volume's under
  // /Desktop. The Loader keeps such a file's base after the last process using it ends; see
  // ImageRegistry::enter.
  bool sealed = false;
};

// Where the loader finds images by name.
//
// There are two sources. The archive is a single mapping of every boot file, so finding one is
// arithmetic. A namespace directory is walked and mapped in advance, before a graph is resolved,
// since resolution is synchronous and cannot wait for messages.
class Source {
public:
  virtual ~Source() = default;

  // The object called `name`, or false if this source lacks it. A DT_NEEDED entry gives only a
  // soname, so that is the only query.
  virtual bool find(const std::string &name, Located &into) const = 0;

  // The source's name, for reporting missing names.
  virtual const char *describe() const = 0;
};

// Where an image was placed. The entry point is used to create its first thread; the bounds are for
// logging, and the executable's program headers for its stack.
struct Layout {
  uintptr_t entryPoint;
  uintptr_t base;
  uintptr_t limit;
  std::vector<Elf64_Phdr> phdrs;
};

// The handles a process is created with, as numbered in the new process's table (as processCreate
// reported them); the values mean nothing in the loader's table.
//
// A struct rather than parameters, so granting something new adds a field here rather than an
// argument to every function on the way to the stack.
//
// Zero means not given. Every program has a service registry; only a program declared by a manifest
// has a provider channel, on which its callers arrive.
struct Bootstrap {
  uint64_t serviceRegistry = 0;
  uint64_t provider = 0;

  // The far end of the image channel (see kAuxImage in user-include/base/module.h).
  uint64_t image = 0;
  uint64_t system = 0;

  // The process's standard streams, or zero if none were given, in which case it has no terminal.
  uint64_t standardIn = 0;
  uint64_t standardOut = 0;
  uint64_t standardError = 0;

  // A stream given as a pipe or pseudoterminal end instead, in stream order: the pages and the
  // end's event.
  uint64_t rings[3] = {};
  uint64_t ringEvents[3] = {};

  // The address of the module table describing a dynamically linked program's objects. Zero for a
  // statically linked program.
  uint64_t modules = 0;

  // The handles a launcher gave beyond the streams, each with its identifier: the table
  // takeStartupHandle reads (see user-include/base/process.h).
  std::vector<desktop::base::StartupHandleEntry> startup;
};

// Maps an image into the target address space. Read-only segments share its pageset, copy-on-write
// if `debugged` (see loadGraph in dynamic.h); writable segments use copy-on-write. Retain the
// returned reservation while the process needs these mappings. Failure releases the partially
// populated reservation.
//
// `payer` is the new process, which pays for the pagesets made for it here (see pagesetCharge);
// its handle needs kCharge. The same holds for every function below and in dynamic.h that takes
// one.
desktop::base::Vmar placeImage(desktop::base::AddressSpaceRef space, desktop::ProcessHandle payer,
                               const Located &image, Layout &layout, bool debugged);

// Builds a process's initial stack for the executable `layout` describes and returns the
// reservation holding it; `stackTop` receives the initial stack pointer. PT_GNU_STACK may request a
// larger stack within the Loader's bound.
//
// The System V layout the C library reads before main: argument count, argument pointers, a null,
// environment pointers, a null, then tag/value pairs ending with AT_NULL, with the strings above
// them.
//
// The addresses are the new process's; the bytes are written through a local mapping of the same
// pages, since there is no way to write into another address space directly.
desktop::base::Vmar buildStack(desktop::base::AddressSpaceRef space, desktop::ProcessHandle payer,
                               const Layout &layout, const char *name, const char *path,
                               const std::vector<std::string> &arguments,
                               const std::vector<std::string> &environment,
                               const Bootstrap &handles, uintptr_t &stackTop);
} // namespace desktop::loader
