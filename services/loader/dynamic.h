/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Dynamic objects
 *   Desktop Loader
 **********************************************************/
#pragma once
#include "image.h"
#include "images.h"

#include <elf.h>
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

namespace desktop::loader {

// One object in a program's graph: the executable, or a shared object reached through DT_NEEDED.
//
// Everything here is read from the file image in its source, which differs from the loaded image. A
// dynamic section's entries are virtual addresses in the loaded image, so reading them from the
// file means translating back through the program headers. `at` below does that, and nothing in
// this structure points into the process being built.
//
// The file can hold anything, and can turn to zeroes while it is read (FileMapping), so what says
// where to read is copied out and checked once: the headers and the counts here are copies, and the
// tables they describe lie within the file. A table's entries are still the file's.
struct Object {
  // The object's name: the soname for a library, since that is what DT_NEEDED refers to, or the
  // archive entry name for the executable.
  std::string name;

  // The path it was opened by, for an object opened by a name containing a slash, and otherwise
  // empty. An open names an object by this or by `name`; see requestedAs.
  std::string path;

  // Its bytes in this process's mapping, and the pageset holding them. Per object rather than per
  // graph, since a program from a volume has one pageset per file while an archive program shares
  // one.
  Payload payload;
  desktop::base::PagesetRef pages;

  // Whether the file can never change; see Located.
  bool sealed = false;

  // The base every process places this file at, while the Loader keeps it; null for an object
  // placed for its process alone, because it is fixed, no window had room, or the process had
  // already reserved those addresses.
  std::shared_ptr<Image> image;

  // The load address and address span. A fixed object (ET_EXEC) loads at its link address with a
  // bias of zero; anything else (ET_DYN) is placed and its bias is wherever that was.
  uintptr_t base = 0;
  uintptr_t span = 0;
  bool fixed = false;

  // Whether it is a program rather than a library: ET_EXEC, or ET_DYN marked DF_1_PIE. A program
  // can only be a graph's root, never needed or opened, and its thread-local block comes first.
  bool executable = false;

  // The program headers, whose PT_LOAD segments lie within the file, where in it they were, and the
  // entry point the ELF header gives.
  std::vector<Elf64_Phdr> phdrs;
  size_t headersOffset = 0;
  uintptr_t entry = 0;

  // Tables PT_DYNAMIC points to, translated to this process's view of the file. Null if absent.
  // The symbol table does not say its size, so `symbolCount` is how many fit in the file after its
  // start. The string table ends with a null.
  const Elf64_Sym *symbols = nullptr;
  size_t symbolCount = 0;
  const char *strings = nullptr;
  size_t stringSize = 0;

  // The two relocation tables. DT_RELA holds everything except the PLT, and its leading
  // DT_RELACOUNT entries are relative and need no symbol lookup; they are usually most of the
  // table.
  const Elf64_Rela *relocations = nullptr;
  size_t relocationCount = 0;
  size_t relativeCount = 0;

  const Elf64_Rela *pltRelocations = nullptr;
  size_t pltRelocationCount = 0;

  // DT_RELR's packed relative relocations, as `-z pack-relative-relocs` links them: an address
  // word, then bitmaps of the words after it. Each adds the base to the word it names, which holds
  // the addend. Null if absent.
  const Elf64_Relr *packedRelocations = nullptr;
  size_t packedRelocationCount = 0;

  // The GNU hash table used for name lookup, which every object here has: a Bloom filter, buckets
  // naming each chain's first symbol, and the chains, which hold a hash for each symbol from
  // `firstSymbol` on. Like the symbol table's, the chains' size is how many fit in the file.
  struct Hash {
    const uint64_t *filter = nullptr;
    const uint32_t *buckets = nullptr;
    const uint32_t *chains = nullptr;
    uint32_t filterWords = 0;
    uint32_t filterShift = 0;
    uint32_t bucketCount = 0;
    uint32_t firstSymbol = 0;
    size_t chainCount = 0;
  };
  Hash hash;

  // The thread-local template, if any. `tlsSize` is the whole block and `tlsImageSize` the
  // initialized part.
  const void *tlsImage = nullptr;
  size_t tlsImageSize = 0;
  size_t tlsSize = 0;
  size_t tlsAlign = 0;
  // Congruence of the template's first byte, which need not itself be aligned.
  size_t tlsBias = 0;

  // The offset of this object's storage in the initial thread block, relative to the thread
  // pointer. Zero for an object with no thread-local storage.
  intptr_t tlsOffset = 0;

  // The slot in a thread's vector holding this object's block. Zero for an object with none, which
  // is also what a thread-local relocation with no symbol resolves to.
  size_t tlsIndex = 0;

  // The initializer array, as a virtual address in the loaded image.
  uintptr_t initArray = 0;
  size_t initCount = 0;

  // The DT_NEEDED names, in order.
  std::vector<std::string> needed;

  // The load this object arrived in: zero for everything the process started with, and one more for
  // each openObject that placed something. Only affects what names may resolve against; see
  // scopeFor.
  size_t group = 0;

  // Whether names defined here are visible to later loads. True for group zero and for groups
  // opened with RTLD_GLOBAL. An object in a local group is visible only to objects loaded with it.
  bool global = true;

  // The file image address of a virtual address, or null if no PT_LOAD's file bytes hold it and the
  // `size` bytes after it. Dynamic section entries are loaded addresses; this reads them from the
  // file.
  const void *at(uintptr_t address, size_t size = 1) const;

  // A string of the string table, or an empty one for an offset outside it.
  const char *string(size_t offset) const { return offset < stringSize ? strings + offset : ""; }

  // The symbol at `index`. Throws InvalidFormatException if the file does not hold that many.
  const Elf64_Sym &symbol(size_t index) const;

  // The address of this object's program headers once placed, which is neither where they were read
  // from nor the ELF header's file offset. Zero if the object does not load them.
  uintptr_t placedHeaders() const;
};

// Whether an image links against other objects: a program with PT_DYNAMIC names dependencies, and
// one without is complete.
bool isDynamic(const Payload &payload);

// Resolves a program's full object graph, in initialization order: each dependency before whatever
// needs it, and the executable last.
//
// Dependencies are resolved by name against `libraries`, since DT_NEEDED gives only a soname: the
// archive during bootstrap and a namespace directory after the handover. Returns false, after
// logging the name, if something is missing or cannot be loaded. The caller asks restoreLostFiles
// (reading.h) whether that was for a file that could not be read, here and of the calls below.
bool resolveGraph(const Source &libraries, const Located &program, const char *programName,
                  std::vector<Object> &objects);

// Adds `name` and its dependencies to an already-resolved graph for a running process, appending
// dependencies first and the named object last, all in one new group.
//
// `added` receives the index of the first new object, which is `objects.size()` if everything was
// already loaded. `root` receives the named object's index either way. Returns false, after logging
// the name, if the source lacks a name or an image cannot be linked.
bool extendGraph(const Source &libraries, const std::string &name, bool global,
                 std::vector<Object> &objects, size_t &added, size_t &root);

// Places and relocates a resolved graph. Read-only segments share source pages, copy-on-write if
// `debugged`, so a debugger can write breakpoints into them; writable segments use private
// pagesets filled here. Relocations must target writable staging segments, so the child needs no
// interpreter for startup binding.
//
// Each object that is not fixed goes at the base `images` keeps for its file, the same in every
// process, or wherever there is room if that cannot be had; see Object::image. A graph whose every
// object is at its file's base is remembered there too, and a later launch of the same graph maps
// what this one made rather than binding anything; `graph` receives it, for the caller to keep
// while the process runs, or null for a graph with an object placed elsewhere.
//
// reservations retains allocated VMARs for the caller; entryPoint receives the biased entry.
// On exception, the caller releases reservations already accumulated. Throws UnexpectedException,
// having kept nothing in `images`, if a file could not be read.
void loadGraph(desktop::base::AddressSpaceRef space, desktop::ProcessHandle payer,
               ImageRegistry &images, std::vector<Object> &objects,
               std::vector<desktop::base::Vmar> &reservations, std::shared_ptr<Graph> &graph,
               uintptr_t &entryPoint, bool debugged);

// Places loaded-object metadata in a separate reservation and returns ownership.
// The initial stack points to it; runtime startup and later thread creation use
// its object locations, constructors and TLS layout. Retain it for the process lifetime.
desktop::base::Vmar placeModules(desktop::base::AddressSpaceRef space, desktop::ProcessHandle payer,
                                 const std::vector<Object> &objects, uintptr_t &address);

// Places and relocates the objects from `added` onward into a running process.
//
// The same placement and binding as loadGraph, resolving against all of `objects`. An object whose
// file's base the process has already reserved, for another object or itself, is placed elsewhere
// for this process alone. TLS modules
// receive new indices for lazy per-thread allocation. Fixed TP-offset relocations against these
// modules throw NotImplementedException; they cannot fit in existing threads' static blocks.
//
// `reservations` gets the object reservations, one per added object in order, and then any
// descriptor-argument reservation, which the caller keeps as long as the process may reach the
// objects. Nothing is appended if loading throws: what was placed is released, the added objects
// are unusable, and the caller drops them.
void loadAdded(desktop::base::AddressSpaceRef space, desktop::ProcessHandle payer,
               ImageRegistry &images, std::vector<Object> &objects, size_t added,
               std::vector<desktop::base::Vmar> &reservations, bool debugged);
} // namespace desktop::loader
