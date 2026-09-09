/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Dynamic objects
 *   Desktop Loader
 **********************************************************/
#pragma once
#include "image.h"

#include <elf.h>
#include <string>
#include <vector>

namespace loader {

// One object in a program's graph: the executable itself, or a shared object some DT_NEEDED
// reached.
//
// Everything here is read out of the file image as it sits in its source, which is not the same as
// the image once it is loaded. A dynamic section's entries are virtual addresses in the loaded
// image, so reading one out of the file means translating it back through the program headers --
// which is what `at` below is for, and why nothing in this structure is a pointer into a process
// that does not exist yet.
struct Object {
  // What the object is called. The soname for a library, since that is what a DT_NEEDED says; the
  // archive entry for the executable, which nothing names by DT_NEEDED.
  std::string name;

  // Where its bytes are, in this process's mapping of them, and the pageset they live in. The
  // second is per object rather than per graph, because a program off a volume is one pageset per
  // file while a program out of the archive is one pageset for all of them.
  Payload payload;
  desktop::base::PagesetRef pages;

  // Where it will be loaded, and how much address space it takes. An executable says where it goes
  // and gets a bias of zero; a shared object is placed and gets the bias of wherever that was.
  uintptr_t base = 0;
  uintptr_t span = 0;
  bool executable = false;

  // The program headers, in the file image.
  const Elf64_Phdr *phdrs = nullptr;
  size_t phdrCount = 0;

  // What PT_DYNAMIC pointed at, translated to this process's view of the file. Null where the
  // object has none of that kind.
  const Elf64_Sym *symbols = nullptr;
  const char *strings = nullptr;
  size_t stringSize = 0;

  // The two relocation tables. DT_RELA carries everything but the PLT, and its leading
  // DT_RELACOUNT entries are relative and need no symbol looked up -- which is most of
  // them, so it is worth knowing.
  const Elf64_Rela *relocations = nullptr;
  size_t relocationCount = 0;
  size_t relativeCount = 0;

  const Elf64_Rela *pltRelocations = nullptr;
  size_t pltRelocationCount = 0;

  // The GNU hash table, which is how a name is looked up. Every object here has one.
  const uint32_t *hash = nullptr;

  // Where the thread-local template is, for an object that has one. `tlsSize` is the whole block
  // and `tlsImageSize` the part of it that is bytes rather than zeroes.
  const void *tlsImage = nullptr;
  size_t tlsImageSize = 0;
  size_t tlsSize = 0;
  size_t tlsAlign = 0;

  // Where in the initial thread block this object's storage sits, negative from the thread pointer,
  // as the x86_64 layout puts it. Zero for an object with no thread-local storage.
  intptr_t tlsOffset = 0;

  // Which slot of a thread's vector holds this object's block. Zero for an object with none, which
  // is what a thread-local relocation against nothing resolves to.
  size_t tlsIndex = 0;

  // What runs before main, as a virtual address in the loaded image.
  uintptr_t initArray = 0;
  size_t initCount = 0;

  // The names this object says it needs, in the order it says them.
  std::vector<std::string> needed;

  // Which load this object arrived in. Zero for everything the process started with; one more for
  // each openObject that had to place something. What it decides is only what a name may be
  // resolved against -- see scopeFor.
  size_t group = 0;

  // Whether names defined here are visible to loads that come later. True for everything in group
  // zero, and for a group opened as RTLD_GLOBAL. An object in a local group answers only the
  // objects loaded with it.
  bool global = true;

  // Where a virtual address lands in the file image, or null if no PT_LOAD covers it. A dynamic
  // section is written in terms of where things will be, and this is what reads them from where
  // they are.
  const void *at(uintptr_t address) const;

  // Where this object's own program headers are once it is placed, which is neither where they were
  // read from nor the file offset the ELF header gives. Zero for an object that does not load them,
  // which nothing could then walk.
  uintptr_t placedHeaders() const;
};

// The whole of what a program is built from, in the order the objects have to be initialised: a
// dependency before whatever needs it, and the executable last.
//
// Resolved by name against `libraries`, because a soname is all a DT_NEEDED gives. Which source
// that is decides where a program's libraries come from: the archive during bootstrap and a
// directory of the namespace after handoff. False, having said which name, if something is missing
// or is not an object this can load.
// Whether an image is made of more than itself: a program with a PT_DYNAMIC names other objects and
// has to be linked against them, and one without is complete as it stands.
bool isDynamic(const Payload &payload);

bool resolveGraph(const Source &libraries, const Located &program, const char *programName,
                  std::vector<Object> &objects);

// Adds `name` and whatever it needs to an already-resolved graph, for a process that is already
// running. Appends dependencies first and the named object last, all in one new group.
//
// `added` receives where the new objects begin, which is `objects.size()` when the name and
// everything it needs were already there -- a load that has nothing to place. `root` receives the
// index of the named object either way. False, having said which name, for a name this source does
// not hold or an image this cannot link.
bool extendGraph(const Source &libraries, const std::string &name, bool global,
                 std::vector<Object> &objects, size_t &added, size_t &root);

// Places and relocates a resolved graph. Read-only segments share source pages; writable
// segments use private pagesets filled here. Relocations must target writable staging
// segments, so the child needs no interpreter for startup binding.
// reservations retains allocated VMARs for the caller; entryPoint receives the biased entry.
// On exception, the caller releases reservations already accumulated.
void loadGraph(desktop::base::AddressSpaceRef space, std::vector<Object> &objects,
               std::vector<desktop::base::Vmar> &reservations, uintptr_t &entryPoint);

// Places loaded-object metadata in a separate reservation and returns ownership.
// The initial stack points to it; runtime startup and later thread creation use
// its object locations, constructors and TLS layout. Retain it for the process lifetime.
desktop::base::Vmar placeModules(desktop::base::AddressSpaceRef space,
                                 const std::vector<Object> &objects, uintptr_t &address);

// Places and relocates the objects from `added` onwards, into a process that is already running.
//
// The same placement and binding loadGraph does, resolving against the whole of `objects` rather
// than only the new ones. What it will not do is thread-local storage: an object with a PT_TLS
// needs a slot in every existing thread's vector, and there is no way to reach one from here.
// Raises NotImplementedException for such an object, having said which it was.
//
// `reservations` is appended to, one entry per placed object, and the caller retains them for as
// long as the process may reach the objects. Nothing is appended on a load that raised: what had
// been placed is released as this returns, which leaves the graph the caller passed in unusable and
// is why the caller drops the objects it added along with it.
void loadAdded(desktop::base::AddressSpaceRef space, std::vector<Object> &objects, size_t added,
               std::vector<desktop::base::Vmar> &reservations);
} // namespace loader
