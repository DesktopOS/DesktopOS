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
// Everything here is read out of the file image as it sits in the boot archive, which is not the
// same as the image once it is loaded. A dynamic section's entries are virtual addresses in the
// loaded image, so reading one out of the file means translating it back through the program
// headers -- which is what `at` below is for, and why nothing in this structure is a pointer into a
// process that does not exist yet.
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

  // Where a virtual address lands in the file image, or null if no PT_LOAD covers it. A dynamic
  // section is written in terms of where things will be, and this is what reads them from where
  // they are.
  const void *at(uintptr_t address) const;
};

// The whole of what a program is built from, in the order the objects have to be initialised: a
// dependency before whatever needs it, and the executable last.
//
// Resolved by name against `libraries`, because a soname is all a DT_NEEDED gives. Which source
// that is decides where a program's libraries come from: the archive for everything the system
// starts with, and a directory of the namespace for a program loaded off a volume. False, having
// said which name, if something is missing or is not an object this can load.
// Whether an image is made of more than itself: a program with a PT_DYNAMIC names other objects and
// has to be linked against them, and one without is complete as it stands.
bool isDynamic(const Payload &payload);

bool resolveGraph(const Source &libraries, const Located &program, const char *programName,
                  std::vector<Object> &objects);

// Places a resolved graph in an address space and relocates it.
//
// Each object is given somewhere to live, its read-only and read-execute segments become mappings
// of the pageset it came in -- shared by every process built from the same image, and correct
// unrelocated because none of these objects has TEXTREL -- and its writable segments become
// pagesets of their own that this process fills.
//
// The relocations are applied here rather than in the process being built. Every relocation offset
// in these objects falls inside a writable segment, so the pages that need patching are exactly the
// ones already mapped here in order to be filled. That is what makes an interpreter inside the
// process unnecessary: by the time the first instruction runs, everything is bound.
//
// `reservations` receives what holds the addresses, which the caller keeps for as long as the
// process does -- a reservation lives exactly as long as a handle names it. `entryPoint` receives
// where the executable begins, biased by wherever it was placed.
//
// Raises on anything that stops the graph being placed. Whatever was reserved before that is in
// `reservations` by then and is the caller's to drop, which releasing it is.
void loadGraph(desktop::base::AddressSpaceRef space, std::vector<Object> &objects,
               std::vector<desktop::base::Vmar> &reservations, uintptr_t &entryPoint);

// Writes the table describing a loaded graph into the process it was loaded into, and says where it
// landed.
//
// Everything the process cannot work out for itself is in it: which objects exist, where each was
// placed, what has to run before main, and how thread-local storage is laid out. The initial stack
// names it, which is how the first thing that runs finds it.
//
// A page of its own rather than more of the stack. It is read for the life of the process -- every
// thread made after the first reads the thread-local part of it -- and a stack is not where to
// leave something that outlives the call that put it there.
//
// What comes back is the reservation holding it, which belongs with the ones the objects went in.
desktop::base::Vmar placeModules(desktop::base::AddressSpaceRef space,
                                 const std::vector<Object> &objects, uintptr_t &address);
} // namespace loader
