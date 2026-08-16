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

  // Where its bytes are, in the archive and in this process's mapping of it.
  Payload payload;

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
  // DT_RELACOUNT entries are R_X86_64_RELATIVE and need no symbol looked up -- which is most of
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
// Resolved by name against the boot archive, because a soname is all a DT_NEEDED gives and there is
// no file system to look one up in. False, having said which name, if something is missing or is
// not an object this can load.
bool resolveGraph(const void *archive, size_t archiveSize, const Payload &program,
                  const char *programName, std::vector<Object> &objects);
} // namespace loader
