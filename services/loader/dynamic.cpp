/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Dynamic objects
 *   Desktop Loader
 **********************************************************/
#include "dynamic.h"
#include "reading.h"

#include <algorithm>

#include <base/handle.h>
#include <base/log.h>
#include <base/module.h>
#include <base/pageset.h>
#include <base/trace.h>
#include <base/vmar.h>
#include <desktop/types.h>
#include <stdio.h>
#include <string.h>
#include <string_view>
#include <utility>

namespace desktop::loader {
namespace {

uintptr_t alignDown(uintptr_t value) { return value & ~(kPageSize - 1); }
uintptr_t alignUp(uintptr_t value) { return alignDown(value + kPageSize - 1); }

// The GNU hash function. Only consistency between the linker and the loader matters.
uint32_t hashName(const char *name) {
  uint32_t hash = 5381;
  for (auto cursor = name; *cursor; ++cursor) {
    hash = (hash << 5) + hash + static_cast<uint8_t>(*cursor);
  }

  return hash;
}

// Finds a name in one object, or null.
//
// A GNU hash table is a Bloom filter, a bucket array and a chain array. The filter makes lookups
// across a graph cheap: a name absent from an object, the common case, is usually rejected by two
// bit tests without walking a chain.
const Elf64_Sym *lookupIn(const Object &object, const char *name, uint32_t hash) {
  const auto &table = object.hash;
  if (!table.bucketCount) {
    return nullptr;
  }

  auto word = table.filter[(hash / 64) % table.filterWords];
  auto mask = (uint64_t{1} << (hash % 64)) | (uint64_t{1} << ((hash >> table.filterShift) % 64));

  // If either bit is clear, the name is certainly absent. Both bits set does not prove presence,
  // since other names can set the same bits.
  if ((word & mask) != mask) {
    return nullptr;
  }

  size_t index = table.buckets[hash % table.bucketCount];
  if (index < table.firstSymbol) {
    return nullptr;
  }

  for (; index - table.firstSymbol < table.chainCount; ++index) {
    auto entry = table.chains[index - table.firstSymbol];

    // The low bit marks the end of a chain rather than being part of the hash, so it is masked out
    // of both.
    if (((entry | 1) == (hash | 1))) {
      const auto &symbol = object.symbol(index);
      if (!strcmp(object.string(symbol.st_name), name)) {
        return &symbol;
      }
    }

    if (entry & 1) {
      return nullptr;
    }
  }

  // A chain with no end, which no linker makes.
  return nullptr;
}

// The objects a name is looked up in, in order.
//
// Within a group the order is the reverse of initialization order, which puts the group's root (the
// executable in group zero, the opened object in others) ahead of its dependencies, so a definition
// in the program overrides one in a library.
//
// Groups are ordered by load, so everything the process started with is searched before anything
// opened later. A local group is not in that order and is searched last, so two separately opened
// objects that define the same name each bind to their own dependencies.
using Scope = std::vector<const Object *>;

// The object a DT_NEEDED name refers to, or null.
const Object *byName(const std::vector<Object> &objects, const std::string &name) {
  for (const auto &object : objects) {
    if (object.name == name) {
      return &object;
    }
  }

  return nullptr;
}

Scope scopeFor(const std::vector<Object> &objects, size_t group) {
  Scope scope;
  scope.reserve(objects.size());

  // The number of groups, and whether the group being bound is already global. Every object in a
  // group has the same global flag, since it is a property of the load.
  size_t groups = 0;
  auto reachable = false;
  for (const auto &object : objects) {
    groups = object.group > groups ? object.group : groups;
    reachable = reachable || ((object.group == group) && object.global);
  }

  for (size_t which = 0; which <= groups; ++which) {
    for (auto i = objects.size(); i-- > 0;) {
      if ((objects[i].group == which) && objects[i].global) {
        scope.push_back(&objects[i]);
      }
    }
  }

  // A local group is searched after everything visible, and only for itself and what it needs.
  if (!reachable) {
    for (auto i = objects.size(); i-- > 0;) {
      if (objects[i].group == group) {
        scope.push_back(&objects[i]);
      }
    }
  }

  // Then whatever the group needs that is not visible: a dependency an earlier local open already
  // placed is in that open's group, not this one, and must still be reachable from here, whether
  // this group is global or local, as glibc keeps each object's dependencies in its scope. libva,
  // opened locally, opens its driver globally, and the driver needs libraries an earlier local
  // open placed.
  std::vector<const Object *> walked;
  for (auto i = objects.size(); i-- > 0;) {
    if (objects[i].group == group) {
      walked.push_back(&objects[i]);
    }
  }
  for (size_t at = 0; at < walked.size(); ++at) {
    for (const auto &name : walked[at]->needed) {
      auto *needed = byName(objects, name);
      if (!needed || (std::find(walked.begin(), walked.end(), needed) != walked.end())) {
        continue;
      }
      walked.push_back(needed);
      if (std::find(scope.begin(), scope.end(), needed) == scope.end()) {
        scope.push_back(needed);
      }
    }
  }

  return scope;
}

// Resolves a name within a scope.
//
// An undefined symbol in an object is a reference, not a definition, so it is skipped.
const Elf64_Sym *resolve(const Scope &scope, const char *name, const Object *&definer,
                         const Object *skip = nullptr) {
  auto hash = hashName(name);

  for (const auto *object : scope) {
    if (object == skip) {
      continue;
    }

    auto symbol = lookupIn(*object, name, hash);
    if (symbol && (symbol->st_shndx != SHN_UNDEF)) {
      definer = object;
      return symbol;
    }
  }

  return nullptr;
}

// How many entries of `size` bytes the file holds from `table`, which is in it.
size_t entriesFrom(const Object &object, const void *table, size_t size) {
  auto end = static_cast<const uint8_t *>(object.payload.data) + object.payload.size;
  return static_cast<size_t>(end - static_cast<const uint8_t *>(table)) / size;
}

// Fills in an object's hash table from its address. False if its parts are not within the file.
bool readHash(Object &object, uintptr_t address) {
  constexpr size_t kHeaderWords = 4;
  uint32_t header[kHeaderWords];
  auto table = static_cast<const uint32_t *>(object.at(address, sizeof(header)));
  if (!table) {
    return false;
  }
  memcpy(header, table, sizeof(header));

  auto &hash = object.hash;
  hash.bucketCount = header[0];
  hash.firstSymbol = header[1];
  hash.filterWords = header[2];
  hash.filterShift = header[3] % 32;

  // In words of four bytes, which no sum of these counts of 32 bits overflows.
  auto words = entriesFrom(object, table + kHeaderWords, sizeof(uint32_t));
  auto before = 2 * size_t{hash.filterWords} + hash.bucketCount;
  if (!hash.filterWords || (before > words)) {
    return false;
  }
  hash.filter = reinterpret_cast<const uint64_t *>(table + kHeaderWords);
  hash.buckets = table + kHeaderWords + 2 * size_t{hash.filterWords};
  hash.chains = hash.buckets + hash.bucketCount;
  hash.chainCount = words - before;
  return true;
}

// A table of `size` bytes at `address`, or null, with the count of its entries, for one the object
// does not have. False if it has one outside its segments.
template <typename Entry>
bool readTable(const Object &object, uintptr_t address, size_t size, const Entry *&table,
               size_t &count) {
  count = size / sizeof(Entry);
  table = count ? static_cast<const Entry *>(object.at(address, size)) : nullptr;
  if (count && !table) {
    desktop::base::logError("%s has relocations outside its own segments.", object.name.c_str());
    return false;
  }
  return true;
}

// Reads the dynamic section of an object whose headers are already read, filling in what the tables
// describe. False if a tag points outside every PT_LOAD, meaning the object is malformed.
bool readDynamic(Object &object, const Elf64_Phdr &dynamic) {
  auto section = static_cast<const Elf64_Dyn *>(object.at(dynamic.p_vaddr, dynamic.p_filesz));
  if (!section) {
    desktop::base::logError("%s has a dynamic section outside its own segments.",
                            object.name.c_str());
    return false;
  }

  std::vector<Elf64_Dyn> entries(section, section + dynamic.p_filesz / sizeof(Elf64_Dyn));
  entries.erase(std::find_if(entries.begin(), entries.end(),
                             [](const auto &entry) { return entry.d_tag == DT_NULL; }),
                entries.end());

  // Two passes, since DT_NEEDED and DT_SONAME are string table offsets and DT_STRTAB may come after
  // them.
  uintptr_t stringAddress = 0;
  size_t stringSize = 0;
  for (const auto &entry : entries) {
    if (entry.d_tag == DT_STRTAB) {
      stringAddress = entry.d_un.d_ptr;
    } else if (entry.d_tag == DT_STRSZ) {
      stringSize = entry.d_un.d_val;
    }
  }

  auto strings =
      stringSize ? static_cast<const char *>(object.at(stringAddress, stringSize)) : nullptr;
  if (!strings || strings[stringSize - 1]) {
    desktop::base::logError("%s has no string table.", object.name.c_str());
    return false;
  }

  object.strings = strings;
  object.stringSize = stringSize;

  uintptr_t hashAddress = 0;
  uintptr_t relocationAddress = 0;
  size_t relocationSize = 0;
  uintptr_t pltAddress = 0;
  size_t pltSize = 0;
  uintptr_t packedAddress = 0;
  size_t packedSize = 0;
  for (const auto &entry : entries) {
    auto address = entry.d_un.d_ptr;

    switch (entry.d_tag) {
    case DT_SYMTAB:
      object.symbols = static_cast<const Elf64_Sym *>(object.at(address));
      break;

    case DT_GNU_HASH:
      hashAddress = address;
      break;

    case DT_RELA:
      relocationAddress = address;
      break;

    case DT_RELASZ:
      relocationSize = entry.d_un.d_val;
      break;

    // The count of leading relative relocations. These need no symbol lookup, so knowing where they
    // end lets most of the work skip lookups.
    case DT_RELACOUNT:
      object.relativeCount = entry.d_un.d_val;
      break;

    case DT_JMPREL:
      pltAddress = address;
      break;

    case DT_RELR:
      packedAddress = address;
      break;

    case DT_RELRSZ:
      packedSize = entry.d_un.d_val;
      break;

    // The only entry size there is. Another would be a format this does not know.
    case DT_RELRENT:
      if (entry.d_un.d_val != sizeof(Elf64_Relr)) {
        desktop::base::logError("%s has packed relocations of %llu bytes each.",
                                object.name.c_str(),
                                static_cast<unsigned long long>(entry.d_un.d_val));
        return false;
      }
      break;

    case DT_PLTRELSZ:
      pltSize = entry.d_un.d_val;
      break;

    case DT_INIT_ARRAY:
      object.initArray = address;
      break;

    case DT_INIT_ARRAYSZ:
      object.initCount = entry.d_un.d_val / sizeof(uintptr_t);
      break;

    case DT_SONAME:
      // The object's own name, which DT_NEEDED entries elsewhere refer to. It overrides the archive
      // entry name, which is currently the same but need not be.
      object.name = object.string(entry.d_un.d_val);
      break;

    case DT_NEEDED:
      object.needed.emplace_back(object.string(entry.d_un.d_val));
      break;

    // A position-independent executable is ET_DYN like a library; only this flag tells them apart.
    case DT_FLAGS_1:
      object.executable = object.executable || (entry.d_un.d_val & DF_1_PIE);
      break;

    default:
      break;
    }
  }

  if (!object.symbols || !readHash(object, hashAddress)) {
    desktop::base::logError("%s has no symbol table to resolve against.", object.name.c_str());
    return false;
  }
  object.symbolCount = entriesFrom(object, object.symbols, sizeof(Elf64_Sym));

  return readTable(object, relocationAddress, relocationSize, object.relocations,
                   object.relocationCount) &&
         readTable(object, pltAddress, pltSize, object.pltRelocations, object.pltRelocationCount) &&
         readTable(object, packedAddress, packedSize, object.packedRelocations,
                   object.packedRelocationCount);
}

// Reads an object's headers from wherever it was found: its type, its segment layout, and its
// dynamic information.
bool readObject(const Located &image, const char *name, Object &object) {
  const auto &payload = image.payload;
  object.name = name;
  object.payload = payload;
  object.pages = image.pages;
  object.sealed = image.sealed;

  if (payload.size < sizeof(Elf64_Ehdr)) {
    desktop::base::logError("%s is too small to be an object.", name);
    return false;
  }

  const auto copied = *static_cast<const Elf64_Ehdr *>(payload.data);
  const auto *header = &copied;
  if (memcmp(header->e_ident, ELFMAG, SELFMAG) != 0 || (header->e_ident[EI_CLASS] != ELFCLASS64) ||
      (header->e_ident[EI_DATA] != ELFDATA2LSB) || (header->e_machine != kElfMachine)) {
    desktop::base::logError("%s is not a little-endian 64-bit %s object.", name, kElfMachineName);
    return false;
  }

  // ET_EXEC is loaded at its link address; ET_DYN is placed anywhere. Nothing else can be loaded.
  if ((header->e_type != ET_EXEC) && (header->e_type != ET_DYN)) {
    desktop::base::logError("%s is neither an executable nor a shared object (type %hu).", name,
                            header->e_type);
    return false;
  }

  object.fixed = header->e_type == ET_EXEC;
  object.executable = object.fixed;

  if (header->e_phentsize != sizeof(Elf64_Phdr)) {
    desktop::base::logError("%s has program headers of the wrong size.", name);
    return false;
  }

  auto table = static_cast<size_t>(header->e_phnum) * sizeof(Elf64_Phdr);
  if ((header->e_phoff >= payload.size) || (table > payload.size - header->e_phoff)) {
    desktop::base::logError("%s has program headers outside itself.", name);
    return false;
  }

  auto phdrs = reinterpret_cast<const Elf64_Phdr *>(static_cast<const uint8_t *>(payload.data) +
                                                    header->e_phoff);
  object.phdrs.assign(phdrs, phdrs + header->e_phnum);
  object.headersOffset = header->e_phoff;
  object.entry = header->e_entry;

  // The object's address span, which must be reserved before placing it. Measured from zero rather
  // than the lowest segment, so a fixed object's bias stays zero and a placed object's span
  // includes any gap before its first segment.
  const Elf64_Phdr *dynamic = nullptr;
  for (const auto &phdr : object.phdrs) {
    if (phdr.p_type == PT_DYNAMIC) {
      dynamic = &phdr;
      continue;
    }

    if (phdr.p_type == PT_TLS) {
      if (object.tlsAlign || phdr.p_filesz > phdr.p_memsz || phdr.p_offset > payload.size ||
          phdr.p_filesz > payload.size - phdr.p_offset ||
          (phdr.p_align && (phdr.p_align & (phdr.p_align - 1))) || phdr.p_memsz > SIZE_MAX / 2 ||
          phdr.p_align > SIZE_MAX / 2) {
        desktop::base::logError("%s has an invalid TLS segment.", name);
        return false;
      }
      object.tlsImage = static_cast<const uint8_t *>(payload.data) + phdr.p_offset;
      object.tlsImageSize = phdr.p_filesz;
      object.tlsSize = phdr.p_memsz;
      object.tlsAlign = phdr.p_align ? phdr.p_align : 1;
      object.tlsBias = phdr.p_vaddr & (object.tlsAlign - 1);
      continue;
    }

    if (phdr.p_type != PT_LOAD) {
      continue;
    }

    // Arranged so no sum can wrap.
    if ((phdr.p_offset > payload.size) || (phdr.p_filesz > payload.size - phdr.p_offset) ||
        (phdr.p_filesz > phdr.p_memsz) || (phdr.p_vaddr > SIZE_MAX / 2) ||
        (phdr.p_memsz > SIZE_MAX / 2)) {
      desktop::base::logError("%s has a segment outside itself.", name);
      return false;
    }

    auto end = phdr.p_vaddr + phdr.p_memsz;
    object.span = end > object.span ? end : object.span;
  }

  if (!object.span) {
    desktop::base::logError("%s has nothing to load.", name);
    return false;
  }

  if (!dynamic) {
    desktop::base::logError("%s has no dynamic section; cannot link it.", name);
    return false;
  }

  return readDynamic(object, *dynamic);
}
} // namespace

const Elf64_Sym &Object::symbol(size_t index) const {
  if (index >= symbolCount) {
    desktop::base::logError("%s refers to symbol %llu, which it does not have.", name.c_str(),
                            static_cast<unsigned long long>(index));
    throw desktop::InvalidFormatException();
  }
  return symbols[index];
}

const void *Object::at(uintptr_t address, size_t size) const {
  for (const auto &phdr : phdrs) {
    if (phdr.p_type != PT_LOAD) {
      continue;
    }

    // Checked against the file size rather than the memory size, since the part of a segment past
    // its file content is zero-filled and not in the file.
    if ((address >= phdr.p_vaddr) && (address - phdr.p_vaddr < phdr.p_filesz) &&
        (size <= phdr.p_filesz - (address - phdr.p_vaddr))) {
      return static_cast<const uint8_t *>(payload.data) + phdr.p_offset + (address - phdr.p_vaddr);
    }
  }

  return nullptr;
}

uintptr_t Object::placedHeaders() const {
  // PT_PHDR gives the address directly. Without it, the headers are wherever the segment covering
  // their file offset places them.
  uintptr_t placed = 0;

  for (const auto &phdr : phdrs) {
    if (phdr.p_type == PT_PHDR) {
      return base + phdr.p_vaddr;
    }

    if ((phdr.p_type == PT_LOAD) && (headersOffset >= phdr.p_offset) &&
        (headersOffset - phdr.p_offset < phdr.p_filesz)) {
      placed = base + phdr.p_vaddr + (headersOffset - phdr.p_offset);
    }
  }

  return placed;
}

bool isDynamic(const Payload &payload) {
  if (payload.size < sizeof(Elf64_Ehdr)) {
    return false;
  }

  auto header = static_cast<const Elf64_Ehdr *>(payload.data);
  auto table = static_cast<size_t>(header->e_phnum) * sizeof(Elf64_Phdr);
  if ((header->e_phoff >= payload.size) || (table > payload.size - header->e_phoff)) {
    return false;
  }

  auto phdrs = reinterpret_cast<const Elf64_Phdr *>(static_cast<const uint8_t *>(payload.data) +
                                                    header->e_phoff);

  for (Elf64_Half i = 0; i < header->e_phnum; ++i) {
    if (phdrs[i].p_type == PT_DYNAMIC) {
      return true;
    }
  }

  return false;
}

bool resolveGraph(const Source &libraries, const Located &program, const char *programName,
                  std::vector<Object> &objects) {
  DESKTOP_TRACE_SCOPE(desktop::TraceCategory::kLoader, "resolveGraph");
  objects.clear();

  Object root;
  if (!readObject(program, programName, root)) {
    return false;
  }

  // Breadth first from the executable, so each dependency comes after what needed it. The list is
  // reversed at the end so initialization runs dependencies before dependents; that is the only
  // ordering guarantee, so no constructor may read a global in another object.
  objects.push_back(std::move(root));

  for (size_t i = 0; i < objects.size(); ++i) {
    // Copied, since loading below can grow the vector and invalidate references.
    auto needed = objects[i].needed;

    for (const auto &name : needed) {
      auto known = false;
      for (const auto &loaded : objects) {
        if (loaded.name == name) {
          known = true;
          break;
        }
      }

      if (known) {
        continue;
      }

      // Looked up by the requested name in the caller's library source: the archive for boot
      // programs, or a namespace directory for programs from a volume. A DT_NEEDED entry is only a
      // soname either way.
      Located found;
      if (!libraries.find(name, found)) {
        desktop::base::logError("%s has no %s, which %s needs.", libraries.describe(), name.c_str(),
                                objects[i].name.c_str());
        return false;
      }

      Object object;
      if (!readObject(found, name.c_str(), object)) {
        return false;
      }

      if (object.executable) {
        desktop::base::logError("%s is an executable, which %s cannot need.", name.c_str(),
                                objects[i].name.c_str());
        return false;
      }

      objects.push_back(std::move(object));
    }
  }

  // Dependencies first: the executable was found first and must be initialized last.
  for (size_t i = 0, j = objects.size() - 1; i < j; ++i, --j) {
    std::swap(objects[i], objects[j]);
  }

  return true;
}

bool extendGraph(const Source &libraries, const std::string &name, bool global,
                 std::vector<Object> &objects, size_t &added, size_t &root) {
  DESKTOP_TRACE_SCOPE(desktop::TraceCategory::kLoader, "extendGraph");
  added = objects.size();

  // A name the process already has resolves to the existing object. Opening one twice is normal
  // (two libraries needing a third do so), and the second open must bind to the first object rather
  // than place another copy. A path names the object opened by that path, and a soname the object
  // with that soname, so the same file opened both ways is two objects; see library/loader.md.
  auto byPath = name.find('/') != std::string::npos;
  for (size_t i = 0; i < objects.size(); ++i) {
    if ((byPath ? objects[i].path : objects[i].name) != name) {
      continue;
    }

    // Requested globally after being loaded locally. This changes only the scope later loads
    // resolve against, and applies to the whole group: an object and those loaded with it are
    // visible together or not at all.
    if (global && !objects[i].global) {
      auto promoted = objects[i].group;
      for (auto &object : objects) {
        object.global = object.global || (object.group == promoted);
      }
    }

    root = i;
    return true;
  }

  // One more than any existing group, so nothing already bound is in this group's scope unless it
  // is global.
  size_t group = 0;
  for (const auto &object : objects) {
    group = object.group > group ? object.group : group;
  }

  ++group;

  Located found;
  if (!libraries.find(name, found)) {
    desktop::base::logDebug("%s has no %s.", libraries.describe(), name.c_str());
    return false;
  }

  Object opened;
  if (!readObject(found, name.c_str(), opened)) {
    return false;
  }

  if (opened.executable) {
    desktop::base::logWarning("%s is an executable, which cannot be opened as an object.",
                              name.c_str());
    return false;
  }

  opened.group = group;
  opened.global = global;
  if (byPath) {
    opened.path = name;
  }
  objects.push_back(std::move(opened));

  // Breadth first from the requested object, over the new objects only; existing objects already
  // have their dependencies.
  for (size_t i = added; i < objects.size(); ++i) {
    // Copied, since loading below can grow the vector and invalidate references.
    auto needed = objects[i].needed;

    for (const auto &required : needed) {
      auto known = false;
      for (const auto &loaded : objects) {
        if (loaded.name == required) {
          known = true;
          break;
        }
      }

      if (known) {
        continue;
      }

      Located image;
      if (!libraries.find(required, image)) {
        desktop::base::logError("%s has no %s, which %s needs.", libraries.describe(),
                                required.c_str(), objects[i].name.c_str());
        return false;
      }

      Object object;
      if (!readObject(image, required.c_str(), object)) {
        return false;
      }

      if (object.executable) {
        desktop::base::logError("%s is an executable, which %s cannot need.", required.c_str(),
                                objects[i].name.c_str());
        return false;
      }

      object.group = group;
      object.global = global;
      objects.push_back(std::move(object));
    }
  }

  // Dependencies first within the new range, as resolveGraph does for the whole graph: initializers
  // run in this order, and a dependency must be initialized before its dependents. Existing objects
  // keep their order.
  for (size_t i = added, j = objects.size() - 1; i < j; ++i, --j) {
    std::swap(objects[i], objects[j]);
  }

  root = objects.size() - 1;
  return true;
}

namespace {

// A wrapper around VmarRef::map, whose address argument comes last so callers can omit it;
// everything here specifies an address.
void mapAt(desktop::base::VmarRef vmar, uintptr_t address, size_t size,
           desktop::MemoryPermissions permissions, desktop::base::PagesetRef pageset, size_t offset,
           uint32_t options = 0) {
  vmar.map(pageset, size, permissions, desktop::MemoryCache::kWriteBack, offset, address, options);
}

// A writable range of the process being built, and this process's view of the same pages.
//
// Relocations are written through the local view. The pages are a separate pageset, mapped here to
// be filled and mapped into the target once complete, so patching them is ordinary local memory
// access rather than reaching into another process.
//
// An object at its file's base starts from the image's reference copy instead, once there is one
// (Image::segments): `reference` is where this process reads it, a relocation whose value is
// already there writes nothing, and a page holding a value this process computes differently is
// copied into `pageset` first, so only those pages are the process's own. The object that places a
// file first fills `pageset` as a private segment would, and hands it to the image as its reference
// copy.
//
// Move-only, since it owns two handles and lives in a vector. If placing or relocating a graph
// fails partway, each span going out of scope releases its pageset and scratch reservation.
struct Span {
  uintptr_t start = 0;
  uintptr_t limit = 0;
  uintptr_t scratch = 0;

  // Where the segment's bytes from the file end, past which it is zero-filled.
  uintptr_t fileEnd = 0;
  desktop::MemoryPermissions permissions = desktop::MemoryPermissions::kReadWrite;

  // The target process's reservation, where the pages are finally mapped. Borrowed from the
  // caller's list, which outlives every span.
  desktop::base::VmarRef vmar;

  // The pages, and the local reservation used to fill them. Both are released as each span is
  // handed over. For a span reading a reference copy, only the pages it differs in, made when the
  // first is needed.
  desktop::base::Pageset pageset;
  desktop::base::Vmar scratchVmar;

  // For an object at its file's base: the image, which of its writable segments this is, and the
  // end of the pages holding file content, which are all a reference copy holds and all a
  // relocation may write.
  Image *image = nullptr;
  size_t segment = 0;
  uintptr_t fileLimit = 0;

  // Whether this span becomes the image's reference copy, or else where this process reads that
  // copy and which of its pages are this process's own.
  bool building = false;
  const uint8_t *reference = nullptr;
  std::vector<bool> differs;

  // Which object in the placement's order this is a segment of, and for a graph built before, its
  // differing pages as that build made them, in place of `pageset`.
  size_t object = 0;
  desktop::base::PagesetRef cached;
};

// Everything placed so far, and the local address to write to reach a given target address.
struct Placement {
  std::vector<Span> spans;
  // Whether read-only segments are mapped copy-on-write, for a process started for a debugger.
  bool privateCode = false;
  // Space for immutable (module, offset) arguments used by dynamic TLS descriptors.
  uintptr_t descriptorNext = 0;
  // The process being built, which pays for every page made for it here.
  desktop::ProcessHandle payer;

  // Which span the last lookup found, tried first: an object's relocations are applied together,
  // and most fall in its data segment, so a lookup is rarely a search.
  size_t lastSpan = 0;

  // Whether `span` holds [address, address + size): within the file's bytes for one at its file's
  // base, which is all a reference copy holds.
  static bool holds(const Span &span, uintptr_t address, size_t size) {
    // Test the lower bound before the subtraction in the third test; an address past the end
    // would wrap it to a huge value that every size fits in.
    auto end = span.image ? span.fileLimit : span.limit;
    return (address >= span.start) && (address < end) && (size <= end - address);
  }

  // The span holding [address, address + size), or null.
  Span *spanAt(uintptr_t address, size_t size) {
    if ((lastSpan < spans.size()) && holds(spans[lastSpan], address, size)) {
      return &spans[lastSpan];
    }

    for (size_t index = 0; index < spans.size(); ++index) {
      if (holds(spans[index], address, size)) {
        lastSpan = index;
        return &spans[index];
      }
    }

    return nullptr;
  }

  // Adds `base` to the word at `address` in place, as a packed relative relocation does: false,
  // changing nothing, unless the word is in memory this process fills, within the bytes it copied
  // from the file. Those are the file's still, since packed relocations are an object's first.
  bool addBase(uintptr_t address, uint64_t base) {
    auto *span = spanAt(address, sizeof(uint64_t));
    if (!span || span->reference || (address + sizeof(uint64_t) > span->fileEnd)) {
      return false;
    }

    auto *word = reinterpret_cast<uint8_t *>(span->scratch + (address - span->start));
    uint64_t value = 0;
    memcpy(&value, word, sizeof(value));
    value += base;
    memcpy(word, &value, sizeof(value));
    return true;
  }

  // Makes the pages of `span` that [offset, offset + size) touches this process's own, copied from
  // the reference copy.
  void own(Span &span, size_t offset, size_t size) {
    if (!span.pageset.valid()) {
      auto extent = span.fileLimit - span.start;
      span.pageset = desktop::base::Pageset::create(extent);
      span.pageset.charge(payer);
      span.scratchVmar = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, extent);
      span.scratch = span.scratchVmar.start();
      mapAt(span.scratchVmar, span.scratch, extent, desktop::MemoryPermissions::kReadWrite,
            span.pageset, 0);
    }

    for (auto page = offset / kPageSize; page <= (offset + size - 1) / kPageSize; ++page) {
      if (!span.differs[page]) {
        span.pageset.alloc(page * kPageSize, kPageSize);
        memcpy(reinterpret_cast<void *>(span.scratch + page * kPageSize),
               span.reference + page * kPageSize, kPageSize);
        span.differs[page] = true;
      }
    }
  }

  // Where to write [address, address + size) directly, for memory that is this process's alone:
  // a private segment, a reference copy being built, or TLS descriptor arguments. Null otherwise.
  void *write(uintptr_t address, size_t size) {
    auto span = spanAt(address, size);
    if (!span || span->reference) {
      return nullptr;
    }
    return reinterpret_cast<void *>(span->scratch + (address - span->start));
  }

  // Stores what a relocation computed. False if no writable segment holds it.
  bool store(uintptr_t address, const void *bytes, size_t size) {
    auto span = spanAt(address, size);
    if (!span) {
      return false;
    }

    auto offset = address - span->start;
    if (span->reference) {
      // The same as the reference copy, or as this process's copy of the page, which began as it.
      if (!memcmp(span->reference + offset, bytes, size)) {
        return true;
      }
      own(*span, offset, size);
    }

    memcpy(reinterpret_cast<void *>(span->scratch + offset), bytes, size);
    return true;
  }

  // The bytes at [address, address + size) as relocated so far, for a copy relocation's source, or
  // null if no writable segment holds them.
  const void *read(uintptr_t address, size_t size) {
    auto span = spanAt(address, size);
    if (!span) {
      return nullptr;
    }

    auto offset = address - span->start;
    if (span->reference) {
      own(*span, offset, size);
    }
    return reinterpret_cast<const void *>(span->scratch + offset);
  }
};

// Places one object's segments.
//
// Read-only and read-execute segments are windows onto the object's pageset, shared with every
// process built from the same image without copying. This is correct only because none of these
// objects has relocations outside a writable segment. They are image mappings (kVmarImage), so
// nothing can write the file they show while the process runs; see library/loader.md#code-files.
// Writable segments get their own pagesets, filled here with the file's bytes and left mapped so
// relocation can patch them, unless the object is at its file's base, when they start from the
// image's reference copy or become it (see Span).
//
// In a process started for a debugger, read-only segments are copy-on-write instead: a debugger's
// breakpoint is a write to code, which the kernel makes only to a span the process could be given a
// copy of (kernel/exceptions.md#memory-and-regions). They still show the shared pages until one is
// written, and a fault maps the pages after it read-only, as in a pageset span.
//
// `index` is the object's place in the graph. `cached` is what a graph built before differs from
// the object's reference copies in, or null.
void placeObject(desktop::base::VmarRef vmar, desktop::ProcessHandle payer, const Object &object,
                 size_t index, const std::vector<Graph::Segment> *cached, Placement &placement) {
  // Which writable segment comes next, counting in program header order, as Image::segments does.
  size_t writable = 0;

  for (size_t i = 0; i < object.phdrs.size(); ++i) {
    const auto &phdr = object.phdrs[i];
    if (phdr.p_type != PT_LOAD) {
      continue;
    }

    auto address = object.base + phdr.p_vaddr;
    auto start = alignDown(address);
    auto limit = alignUp(address + phdr.p_memsz);

    // A segment must start at the same page offset in memory as in the file, or no mapping can
    // place it.
    if ((phdr.p_vaddr % kPageSize) != (phdr.p_offset % kPageSize)) {
      desktop::base::logError("%s segment %llu is not page-congruent with its file offset.",
                              object.name.c_str(), static_cast<unsigned long long>(i));
      throw desktop::InvalidFormatException();
    }

    if (!(phdr.p_flags & PF_W)) {
      auto permissions = (phdr.p_flags & PF_X) ? desktop::MemoryPermissions::kReadExecute
                                               : desktop::MemoryPermissions::kRead;
      mapAt(vmar, start, limit - start, permissions, object.pages,
            object.payload.offset + alignDown(phdr.p_offset), desktop::kVmarImage);
      // An allocation over a read-only pageset mapping makes it copy-on-write.
      if (placement.privateCode) {
        vmar.alloc(limit - start, permissions, start);
      }
      continue;
    }

    auto extent = limit - start;

    Span span;
    span.start = start;
    span.limit = limit;
    span.fileEnd = address + phdr.p_filesz;
    span.permissions = (phdr.p_flags & PF_X) ? desktop::MemoryPermissions::kReadWriteExecute
                                             : desktop::MemoryPermissions::kReadWrite;
    span.vmar = vmar;

    if (object.image) {
      span.image = object.image.get();
      span.segment = writable++;
      span.fileLimit = alignUp(address + phdr.p_filesz);
      span.object = index;

      if (object.image->relocated) {
        const auto &reference = object.image->segments[span.segment];
        span.reference = reinterpret_cast<const uint8_t *>(reference.view.start());
        if (cached) {
          const auto &segment = (*cached)[span.segment];
          span.differs = segment.differs;
          span.cached = segment.pages;
        } else {
          span.differs.assign((span.fileLimit - start) / kPageSize, false);
        }
        placement.spans.push_back(std::move(span));
        continue;
      }

      // The reference copy holds only the pages with file content, so a process's zero-filled
      // pages are its own from the start rather than shared zeroes it would copy when written.
      span.building = true;
      extent = span.fileLimit - start;
      if (!extent) {
        placement.spans.push_back(std::move(span));
        continue;
      }
    }

    span.pageset = desktop::base::Pageset::create(extent);
    span.pageset.charge(payer);
    span.pageset.alloc(0, extent);

    // A local mapping to fill it through, since a pageset has no address.
    span.scratchVmar = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, extent);
    span.scratch = span.scratchVmar.start();
    mapAt(span.scratchVmar, span.scratch, extent, desktop::MemoryPermissions::kReadWrite,
          span.pageset, 0);

    // The file's bytes at their offset within the page range. The rest of the pageset is already
    // zero, as the part of a segment past its file content must be.
    memcpy(reinterpret_cast<void *>(span.scratch + (address - start)),
           static_cast<const uint8_t *>(object.payload.data) + phdr.p_offset, phdr.p_filesz);

    placement.spans.push_back(std::move(span));
  }
}

// The function TLS descriptors are bound to. It is in the base library, which every dynamically
// linked program is bound against, and is named explicitly since the loader and the library must
// agree on it.
constexpr const char *kTlsDescriptorResolver = "__desktop_tlsdesc_static";

// Applies one object's relocations, writing through the placement rather than into the process.
//
// An object whose image already has a reference copy skips its relative relocations, whose values
// depend only on the base and are in the copy already.
void relocateObject(const Scope &scope, const Object &object, Placement &placement, size_t &applied,
                    size_t &unresolved) {
  auto reused = object.image && object.image->relocated;

  auto apply = [&](const Elf64_Rela &entry, bool knownRelative) {
    auto type = ELF64_R_TYPE(entry.r_info);
    auto address = object.base + entry.r_offset;

    // Every relocation these objects carry targets a writable segment. One that does not cannot be
    // loaded this way, and is reported rather than patching something about to be mapped read-only.
    auto put = [&](const void *bytes, size_t size) {
      if (!placement.store(address, bytes, size)) {
        desktop::base::logError("%s has a relocation at %llx outside any writable segment.",
                                object.name.c_str(),
                                static_cast<unsigned long long>(entry.r_offset));
        throw desktop::InvalidFormatException();
      }
    };
    auto put64 = [&](uint64_t value) { put(&value, sizeof(value)); };

    if (knownRelative || (type == kRelocationRelative)) {
      if (!reused) {
        put64(object.base + entry.r_addend);
        ++applied;
      }
      return;
    }

    const Object *definer = nullptr;
    const Elf64_Sym *symbol = nullptr;
    auto index = ELF64_R_SYM(entry.r_info);

    if (index) {
      const auto &reference = object.symbol(index);
      auto name = object.string(reference.st_name);

      // A copy relocation always takes its value from another object: the executable reserved room
      // for the object, and the definition being copied is the library's. Searching the executable
      // itself would find its own reserved room.
      symbol = resolve(scope, name, definer, type == kRelocationCopy ? &object : nullptr);

      // An undefined weak reference resolves to zero, which lets code test whether something
      // exists.
      //
      // An undefined strong reference is counted rather than rejected, and also becomes zero. A
      // graph rooted at a library is legitimately incomplete until the executable completes it (the
      // executable provides the runtime the C library needs), so the count is reported. Calling
      // through such a slot faults.
      if (!symbol && (ELF64_ST_BIND(reference.st_info) != STB_WEAK)) {
        ++unresolved;
      }
    }

    // How a non-PIE executable handles a data object a library defines: the linker reserved space
    // in the executable, and every reference, including the library's, binds to it. This keeps one
    // std::cout and one typeinfo per type, which matters because RTTI compares types by address.
    //
    // The bytes come from the placement if the definition is in writable memory (already
    // relocated), and from the file otherwise, since read-only segments are loaded as written.
    if (type == kRelocationCopy) {
      if (!symbol) {
        desktop::base::logWarning("%s has a copy relocation for an undefined symbol.",
                                  object.name.c_str());
        throw desktop::NotFoundException();
      }

      size_t size = symbol->st_size;
      auto source = placement.read(definer->base + symbol->st_value, size);
      if (!source) {
        source = definer->at(symbol->st_value, size);
      }

      if (!source) {
        desktop::base::logInfo("%s has a copy relocation whose source is not readable.",
                               object.name.c_str());
        throw desktop::InvalidFormatException();
      }

      // Copied out first, since storing can make a page of the source's segment this process's own.
      auto bytes = static_cast<const uint8_t *>(source);
      std::vector<uint8_t> copied(bytes, bytes + size);
      put(copied.data(), copied.size());
      ++applied;
      return;
    }

    // A thread-local symbol's offset from the thread pointer, which both forms below need. No
    // symbol means the object's own storage: an unnamed thread-local variable still lives in this
    // object's block.
    auto threadOffset = [&] {
      auto owner = symbol ? definer : &object;
      return owner->tlsOffset + static_cast<intptr_t>(symbol ? symbol->st_value : 0) +
             entry.r_addend;
    };

    // Startup modules have a fixed TP offset. Later modules use an immutable (module, offset)
    // argument in a separate read-only mapping; the resolver allocates this thread's block lazily.
    if (type == kRelocationTlsDescriptor) {
      uint64_t descriptor[2];

      const Object *resolverDefiner = nullptr;
      auto owner = symbol ? definer : &object;
      auto dynamic = owner->group != 0;
      auto resolverName = dynamic ? "__desktop_tlsdesc_dynamic" : kTlsDescriptorResolver;
      auto resolver = resolve(scope, resolverName, resolverDefiner);
      if (!resolver) {
        desktop::base::logWarning("%s uses thread-local descriptors, but nothing defines %s.",
                                  object.name.c_str(), resolverName);
        throw desktop::NotFoundException();
      }

      descriptor[0] = resolverDefiner->base + resolver->st_value;
      if (dynamic) {
        auto argument = placement.descriptorNext;
        auto words = reinterpret_cast<uint64_t *>(placement.write(argument, 2 * sizeof(uint64_t)));
        if (!words) {
          throw desktop::InvalidFormatException();
        }
        words[0] = owner->tlsIndex;
        words[1] = (symbol ? symbol->st_value : 0) + entry.r_addend;
        descriptor[1] = argument;
        placement.descriptorNext += 2 * sizeof(uint64_t);
      } else {
        descriptor[1] = static_cast<uint64_t>(threadOffset());
      }
      put(descriptor, sizeof(descriptor));
      ++applied;
      return;
    }

    uint64_t value = 0;

    switch (type) {
    case kRelocationAbsolute:
      value = (symbol ? definer->base + symbol->st_value : 0) + entry.r_addend;
      break;

    case kRelocationGlobalData:
    case kRelocationJumpSlot:
      value = symbol ? definer->base + symbol->st_value : 0;
      break;

    // The thread-local module of the symbol. mlibc treats this as an opaque SharedObject * it never
    // dereferences, so it is the object's slot index in the thread's vector, making lookup a
    // subscript.
    case kRelocationTlsModule:
      // Writing the unused slot instead would resolve every unnamed thread-local access against a
      // null block.
      value = static_cast<uint64_t>(symbol ? definer->tlsIndex : object.tlsIndex);
      break;

    // The offset within that block. A thread-local symbol's value is already an offset within its
    // object's segment, so placement does not affect it.
    case kRelocationTlsOffset:
      value = (symbol ? symbol->st_value : 0) + entry.r_addend;
      break;

    // The same offset the descriptor above provides, for an object linked knowing its block is in
    // the initial set, so no function call is needed.
    case kRelocationTlsPointer:
      if ((symbol ? definer : &object)->group != 0) {
        desktop::base::logWarning("%s requires a static offset for dynamically loaded TLS.",
                                  object.name.c_str());
        throw desktop::NotImplementedException();
      }
      value = static_cast<uint64_t>(threadOffset());
      break;

    default:
      desktop::base::logInfo("%s has an unsupported relocation type %llu.", object.name.c_str(),
                             static_cast<unsigned long long>(type));
      throw desktop::InvalidFormatException();
    }

    put64(value);
    ++applied;
  };

  // Packed relative relocations, which an image's reference copy already holds as the leading
  // relative ones of the table below. Each adds the base to the word it names, which holds the
  // file's value still, in place (Placement::addBase), or else read from the file, which is where
  // its segment's bytes came from. Chromium's are about a million, so each is a few instructions.
  if (!reused) {
    auto relocate = [&](uintptr_t offset) {
      if (placement.addBase(object.base + offset, object.base)) {
        ++applied;
        return;
      }

      auto *word = static_cast<const uint64_t *>(object.at(offset, sizeof(uint64_t)));
      uint64_t value = 0;
      if (word) {
        memcpy(&value, word, sizeof(value));
        value += object.base;
      }
      if (!word || !placement.store(object.base + offset, &value, sizeof(value))) {
        desktop::base::logError("%s has a packed relocation at %llx outside any writable segment.",
                                object.name.c_str(), static_cast<unsigned long long>(offset));
        throw desktop::InvalidFormatException();
      }
      ++applied;
    };

    // An even entry is the address of a word to relocate, and starts a run there; an odd one is a
    // bitmap of the 63 words after the run's last, whose low bit only marks it as a bitmap.
    uintptr_t next = 0;
    for (size_t i = 0; i < object.packedRelocationCount; ++i) {
      auto entry = object.packedRelocations[i];
      if (!(entry & 1)) {
        relocate(entry);
        next = entry + sizeof(uint64_t);
        continue;
      }

      auto bits = entry >> 1;
      for (uintptr_t at = next; bits; bits >>= 1, at += sizeof(uint64_t)) {
        if (bits & 1) {
          relocate(at);
        }
      }
      next += 63 * sizeof(uint64_t);
    }
  }

  // The leading DT_RELACOUNT entries are relative, and are most of the table; handling them here
  // keeps symbol lookup off most of the work, and skipping them all of it.
  for (size_t i = reused ? object.relativeCount : 0; i < object.relocationCount; ++i) {
    apply(object.relocations[i], i < object.relativeCount);
  }

  for (size_t i = 0; i < object.pltRelocationCount; ++i) {
    apply(object.pltRelocations[i], false);
  }
}

// Names an object's reservation in the kernel's fault reports, with the base its symbols are
// relative to, so a fault in it is reported as the offset its debug file is read at. See
// library/loader.md.
void label(const desktop::base::Vmar &reservation, const Object &object) {
  reservation.label(object.name.c_str(), object.name.size(), object.base);
}

// Maps every span into the process, which until now has seen none of its writable segments, and
// drops this process's write access to each as it goes.
//
// Every byte the spans were made from has been read by now, so this is where a file that could not
// be fails the load: before its image is given a reference copy that later processes would share.
//
// A private span is mapped as it is. A span that built its image's reference copy gives the image
// its pages first, and is then mapped like any span reading a reference copy: its file pages run by
// run from the copy or from this process's own copies of them, both read-only and as images, so
// nothing can map them writable, and then the whole segment made copy-on-write, its zero-filled
// part included.
void handOver(Placement &placement) {
  if (fileLost()) {
    throw desktop::UnexpectedException();
  }

  for (auto &span : placement.spans) {
    if (!span.image) {
      mapAt(span.vmar, span.start, span.limit - span.start, span.permissions, span.pageset, 0);

      // Released here rather than at the end of the scope, so write access is dropped as each span
      // is handed over. reset() rather than close(): if the handover threw, that failure is already
      // being reported, and a second one from releasing the mapping would replace it.
      span.scratchVmar.reset();
      span.pageset.reset();
      continue;
    }

    // Before anything maps these pages as an image, which no writable mapping may coexist with.
    span.scratchVmar.reset();

    auto pages = (span.fileLimit - span.start) / kPageSize;
    if (span.building) {
      auto &segments = span.image->segments;
      if (segments.size() <= span.segment) {
        segments.resize(span.segment + 1);
      }

      auto &segment = segments[span.segment];
      segment.start = span.start;
      segment.fileLimit = span.fileLimit;
      segment.pages = std::move(span.pageset);
      segment.view.reset();
      if (pages) {
        segment.view =
            desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, pages * kPageSize);
        mapAt(segment.view, segment.view.start(), pages * kPageSize,
              desktop::MemoryPermissions::kRead, segment.pages, 0);
      }
      span.differs.assign(pages, false);
    }

    desktop::base::PagesetRef reference = span.image->segments[span.segment].pages;
    desktop::base::PagesetRef mine = span.pageset.valid() ? span.pageset : span.cached;
    for (size_t page = 0; page < pages;) {
      auto own = span.differs[page];
      auto end = page + 1;
      while ((end < pages) && (span.differs[end] == own)) {
        ++end;
      }

      mapAt(span.vmar, span.start + page * kPageSize, (end - page) * kPageSize,
            desktop::MemoryPermissions::kRead, own ? mine : reference, page * kPageSize,
            desktop::kVmarImage);
      page = end;
    }

    // An allocation over read-only pageset mappings makes them copy-on-write, and fills the rest
    // with zero-filled memory. The differing pages stay with the span, which the caller may keep
    // for later launches of the same graph; nothing writes them now.
    span.vmar.alloc(span.limit - span.start, span.permissions, span.start);
  }

  // Complete only once every segment is, so a failure partway leaves the copy to be built again.
  for (auto &span : placement.spans) {
    if (span.building) {
      span.image->relocated = true;
    }
  }
}

// Makes read-only the ranges the linker needed writable only for relocation, in the objects from
// `first` on, whose reservations are `reservations` from its start. A RELRO header need not be
// page-aligned, but protection is, so the pages it touches are protected; the linker places
// anything that must stay writable on the following page.
//
// Done after every mapping, since a RELRO range may span adjacent mappings. A process being built
// has no thread yet, so nothing can observe the interval between mapping and protection.
void protectRelocated(const std::vector<Object> &objects,
                      const std::vector<desktop::base::Vmar> &reservations, size_t first) {
  for (size_t i = first; i < objects.size(); ++i) {
    const auto &object = objects[i];

    for (const auto &phdr : object.phdrs) {
      if ((phdr.p_type != PT_GNU_RELRO) || !phdr.p_memsz) {
        continue;
      }

      auto start = alignDown(object.base + phdr.p_vaddr);
      auto limit = alignUp(object.base + phdr.p_vaddr + phdr.p_memsz);
      reservations[i - first].protect(start, limit - start, desktop::MemoryPermissions::kRead);
    }
  }
}

// The reservation for an object that is not fixed: at its file's base if the process has those
// addresses free, which records the image in the object, and otherwise wherever there is room.
desktop::base::Vmar reserveObject(desktop::base::AddressSpaceRef space, ImageRegistry &images,
                                  Object &object) {
  auto size = alignUp(object.span);
  object.image = images.enter(object.pages, object.payload.offset, size, object.sealed);
  if (object.image) {
    auto start = object.image->base;
    desktop::VmarHandle handle;
    auto status = desktop::base::vmarReserve(space, size, 0, &start, &handle);
    if (status == desktop::SystemCallError::kSuccess) {
      return desktop::base::Vmar(desktop::base::VmarRef(handle, start, size));
    }

    // Taken in this process, which can only be by something it reserved itself, or by the same file
    // opened as another object.
    if (status != desktop::SystemCallError::kExists) {
      desktop::base::check(status);
    }
    desktop::base::logInfo("%s's addresses are taken in this process, so it is placed elsewhere.",
                           object.name.c_str());
    object.image.reset();
  }

  return desktop::base::Vmar::reserve(space, size);
}
} // namespace

void loadGraph(desktop::base::AddressSpaceRef space, desktop::ProcessHandle payer,
               ImageRegistry &images, std::vector<Object> &objects,
               std::vector<desktop::base::Vmar> &reservations, std::shared_ptr<Graph> &graph,
               uintptr_t &entryPoint, bool debugged) {
  DESKTOP_TRACE_SCOPE(desktop::TraceCategory::kLoader, "loadGraph");
  Placement placement;
  placement.privateCode = debugged;
  placement.payer = payer;

  // Place the executable's TLS block first: local-exec references already encode its ABI offset and
  // cannot be relocated. Architecture helpers define offsets relative to the thread pointer. TLS
  // index zero is left for objects without TLS.
  size_t tlsIndex = 1;
  uint64_t tlsExtent = kTlsReserved;

  auto assignTls = [&](Object &object) {
    if (!object.tlsSize) {
      return;
    }

    object.tlsIndex = tlsIndex++;
    auto align = object.tlsAlign ? object.tlsAlign : 1;

    if (kTlsAboveThreadPointer) {
      // Preserve the template's first-byte congruence, so each symbol has its ELF alignment.
      tlsExtent += (object.tlsBias - tlsExtent) & (align - 1);
      object.tlsOffset = static_cast<intptr_t>(tlsExtent);
      tlsExtent += object.tlsSize;
    } else {
      // Each block ends where the previous one began, so the size is added first and the offset is
      // the negated running total.
      tlsExtent += object.tlsSize + object.tlsBias;
      tlsExtent = ((tlsExtent + align - 1) & ~(align - 1)) - object.tlsBias;
      object.tlsOffset = -static_cast<intptr_t>(tlsExtent);
    }
  };

  for (auto &object : objects) {
    if (object.executable) {
      assignTls(object);
    }
  }

  for (auto &object : objects) {
    if (!object.executable) {
      assignTls(object);
    }
  }

  // Every base is decided before anything is placed, since a relocation in the first object can
  // refer to a symbol in the last.
  //
  // Reservations stay parallel to `objects`, because placeObject below pairs them by index. The two
  // passes only change the order addresses are claimed in.
  reservations.resize(objects.size());

  auto reserve = [&](size_t index) {
    auto &object = objects[index];

    // A fixed executable goes at its link address; anything else at its file's base.
    uintptr_t start = 0;
    if (object.fixed) {
      for (const auto &phdr : object.phdrs) {
        if (phdr.p_type == PT_LOAD) {
          start = alignDown(phdr.p_vaddr);
          break;
        }
      }
    }

    // In both cases the reservation holds those addresses for the life of the process.
    auto reservation =
        object.fixed
            ? desktop::base::Vmar::reserve(space, alignUp(object.span) - alignDown(start), start)
            : reserveObject(space, images, object);

    start = reservation.start();
    object.base = object.fixed ? 0 : start;
    label(reservation, object);
    reservations[index] = std::move(reservation);

    if (object.executable) {
      entryPoint = object.base + object.entry;
    }
  };

  // Reserve the executable first, so a fixed one's address is free when it is claimed.
  for (size_t i = 0; i < objects.size(); ++i) {
    if (objects[i].executable) {
      reserve(i);
    }
  }

  for (size_t i = 0; i < objects.size(); ++i) {
    if (!objects[i].executable) {
      reserve(i);
    }
  }

  // A graph whose every object is at its file's base binds the same way at each launch, so the one
  // built before, if there is one, is mapped as it was. Only an object opened as a second copy of a
  // file is placed elsewhere, which no graph at startup has, so this is every graph in practice.
  std::vector<const Image *> files;
  for (const auto &object : objects) {
    files.push_back(object.image.get());
  }
  auto cacheable = std::find(files.begin(), files.end(), nullptr) == files.end();
  graph = cacheable ? images.findGraph(files) : nullptr;

  desktop::base::traceBegin(desktop::TraceCategory::kLoader, "placeObjects");
  for (size_t i = 0; i < objects.size(); ++i) {
    placeObject(reservations[i], payer, objects[i], i, graph ? &graph->objects[i] : nullptr,
                placement);
  }
  desktop::base::traceEnd(desktop::TraceCategory::kLoader, "placeObjects");

  if (graph) {
    handOver(placement);
    protectRelocated(objects, reservations, 0);
    desktop::base::logDebug("Placed %llu objects as before.",
                            static_cast<unsigned long long>(objects.size()));
    return;
  }

  DESKTOP_TRACE_SCOPE(desktop::TraceCategory::kLoader, "relocateObjects");

  auto scope = scopeFor(objects, 0);

  size_t applied = 0;
  size_t unresolved = 0;
  for (const auto &object : objects) {
    size_t each = 0;
    size_t missing = 0;
    relocateObject(scope, object, placement, each, missing);
    desktop::base::traceCounter(desktop::TraceCategory::kLoader, "relocations", each);

    // One log call, so the line arrives intact. The unresolved-names clause is empty when there are
    // none.
    char unanswered[64] = {};
    if (missing) {
      snprintf(unanswered, sizeof(unanswered), ", %llu unresolved names",
               static_cast<unsigned long long>(missing));
    }

    desktop::base::logDebug("  %s at %llx: %llu relocations applied%s.", object.name.c_str(),
                            static_cast<unsigned long long>(object.base),
                            static_cast<unsigned long long>(each), unanswered);
    applied += each;
    unresolved += missing;
  }

  // Only now mapped into the process, so it never sees an unbound page.
  handOver(placement);
  protectRelocated(objects, reservations, 0);

  // Remembered for the next launch of the same graph, with the pages this one made its own.
  if (cacheable) {
    graph = std::make_shared<Graph>();
    graph->objects.resize(objects.size());
    for (const auto &object : objects) {
      graph->images.push_back(object.image);
      graph->objects[graph->images.size() - 1].resize(object.image->segments.size());
    }
    for (auto &span : placement.spans) {
      if (span.image) {
        auto &segment = graph->objects[span.object][span.segment];
        segment.differs = std::move(span.differs);
        segment.pages = std::move(span.pageset);
      }
    }
    images.addGraph(graph);
  }

  desktop::base::logDebug(
      "Placed %llu objects and applied %llu relocations, %llu unresolved names.",
      static_cast<unsigned long long>(objects.size()), static_cast<unsigned long long>(applied),
      static_cast<unsigned long long>(unresolved));
}

void loadAdded(desktop::base::AddressSpaceRef space, desktop::ProcessHandle payer,
               ImageRegistry &images, std::vector<Object> &objects, size_t added,
               std::vector<desktop::base::Vmar> &reservations, bool debugged) {
  DESKTOP_TRACE_SCOPE(desktop::TraceCategory::kLoader, "loadAdded");
  if (added >= objects.size()) {
    return;
  }

  // Module IDs are never reused after a successful load. Failed loads are dropped by the
  // caller, so their unpublished IDs can be assigned again on the next attempt.
  size_t tlsIndex = 1;
  for (size_t i = 0; i < added; ++i) {
    tlsIndex = std::max(tlsIndex, objects[i].tlsIndex + 1);
  }
  size_t descriptors = 0;
  for (size_t i = added; i < objects.size(); ++i) {
    auto &object = objects[i];
    if (object.tlsSize) {
      object.tlsIndex = tlsIndex++;
    }
    for (size_t j = 0; j < object.relocationCount; ++j) {
      descriptors += ELF64_R_TYPE(object.relocations[j].r_info) == kRelocationTlsDescriptor;
    }
    for (size_t j = 0; j < object.pltRelocationCount; ++j) {
      descriptors += ELF64_R_TYPE(object.pltRelocations[j].r_info) == kRelocationTlsDescriptor;
    }
  }

  // Kept apart from the caller's list until every object is bound. If loading throws partway, these
  // release their addresses on scope exit, leaving the process unchanged.
  std::vector<desktop::base::Vmar> placed(objects.size() - added);

  for (size_t i = added; i < objects.size(); ++i) {
    auto &object = objects[i];

    // At its file's base, or anywhere with room. extendGraph rejects executables, so nothing is
    // fixed.
    auto reservation = reserveObject(space, images, object);
    object.base = reservation.start();
    label(reservation, object);
    placed[i - added] = std::move(reservation);
  }

  Placement placement;
  placement.privateCode = debugged;
  placement.payer = payer;
  for (size_t i = added; i < objects.size(); ++i) {
    placeObject(placed[i - added], payer, objects[i], i, nullptr, placement);
  }

  if (descriptors) {
    // Reserve separately from ELF segments. Arguments survive relocation and are read-only in
    // the child, with the same ownership and rollback boundary as the placed objects.
    auto extent = alignUp(descriptors * 2 * sizeof(uint64_t));
    auto reservation = desktop::base::Vmar::reserve(space, extent);
    Span span;
    span.start = reservation.start();
    span.limit = span.start + extent;
    span.permissions = desktop::MemoryPermissions::kRead;
    span.vmar = reservation;
    span.pageset = desktop::base::Pageset::create(extent);
    span.pageset.charge(payer);
    span.pageset.alloc(0, extent);
    span.scratchVmar = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, extent);
    span.scratch = span.scratchVmar.start();
    mapAt(span.scratchVmar, span.scratch, extent, desktop::MemoryPermissions::kReadWrite,
          span.pageset, 0);
    placement.descriptorNext = span.start;
    placement.spans.push_back(std::move(span));
    placed.push_back(std::move(reservation));
  }

  // Resolved against the whole graph, not only the new part, since new objects mostly refer to the
  // C library the process was built with.
  auto scope = scopeFor(objects, objects[added].group);

  size_t applied = 0;
  const Object *incomplete = nullptr;
  size_t unresolved = 0;
  for (size_t i = added; i < objects.size(); ++i) {
    size_t each = 0;
    size_t missing = 0;
    relocateObject(scope, objects[i], placement, each, missing);

    desktop::base::logDebug("  %s at %llx: %llu relocations applied.", objects[i].name.c_str(),
                            static_cast<unsigned long long>(objects[i].base),
                            static_cast<unsigned long long>(each));
    applied += each;

    if (missing && !incomplete) {
      incomplete = &objects[i];
      unresolved = missing;
    }
  }

  // An unresolved name is a failure here, unlike at startup. A graph rooted at the executable is
  // legitimately incomplete until the executable completes it; an object opened into a running
  // process has everything it will ever have, so an unresolved name would fault when called.
  if (incomplete) {
    desktop::base::logWarning("%s has %llu unresolved names.", incomplete->name.c_str(),
                              static_cast<unsigned long long>(unresolved));
    throw desktop::UnresolvedSymbolException();
  }

  handOver(placement);

  // As in loadGraph. Unlike loadGraph, threads are running, but none can reach an object whose
  // address it has not been given.
  protectRelocated(objects, placed, added);

  desktop::base::logDebug("Placed %llu further objects and applied %llu relocations.",
                          static_cast<unsigned long long>(objects.size() - added),
                          static_cast<unsigned long long>(applied));

  for (auto &reservation : placed) {
    reservations.push_back(std::move(reservation));
  }
}

desktop::base::Vmar placeModules(desktop::base::AddressSpaceRef space, desktop::ProcessHandle payer,
                                 const std::vector<Object> &objects, uintptr_t &address) {
  // The names follow the table in the same mapping, so one mapping holds everything and the names
  // are readable by the process rather than pointers into the loader.
  size_t names = 0;
  for (const auto &object : objects) {
    names += object.name.size() + 1;
  }

  auto header = sizeof(desktop::base::Modules) + objects.size() * sizeof(desktop::base::Module);
  auto extent = alignUp(header + names);

  auto pageset = desktop::base::Pageset::create(extent);
  pageset.charge(payer);
  pageset.alloc(0, extent);

  // The target address is chosen before writing, since the table points at its own strings and
  // those addresses must be the process's, not this one's.
  auto vmar = desktop::base::Vmar::reserve(space, extent);
  auto start = vmar.start();

  auto scratchVmar = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, extent);
  auto scratch = scratchVmar.start();
  mapAt(scratchVmar, scratch, extent, desktop::MemoryPermissions::kReadWrite, pageset, 0);

  auto table = reinterpret_cast<desktop::base::Modules *>(scratch);
  table->count = objects.size();
  table->tlsInitialSize = 0;
  table->tlsAlign = alignof(uint64_t);
  table->tlsSlots = 1;

  auto text = header;
  for (size_t i = 0; i < objects.size(); ++i) {
    const auto &object = objects[i];
    auto &module = table->modules[i];

    module.base = object.base;
    module.phdrCount = object.phdrs.size();
    module.initArray = object.initArray ? object.base + object.initArray : 0;
    module.initCount = object.initCount;

    // The program headers' address in the process, which is neither where they were read from nor
    // the file offset the header gives. An executable maps file offset zero at its link address,
    // and placedHeaders accounts for that difference.
    module.phdrs = object.placedHeaders();

    if (!module.phdrs) {
      desktop::base::logError("%s does not load its own program headers, so they cannot be walked.",
                              object.name.c_str());
      throw desktop::InvalidFormatException();
    }

    module.name = start + text;
    memcpy(reinterpret_cast<void *>(scratch + text), object.name.c_str(), object.name.size() + 1);
    text += object.name.size() + 1;

    module.tlsImage = 0;
    module.tlsImageSize = object.tlsImageSize;
    module.tlsSize = object.tlsSize;
    module.tlsAlign = object.tlsAlign;
    module.tlsBias = object.tlsBias;
    module.tlsOffset = object.tlsOffset;
    module.tlsIndex = object.tlsIndex;

    if (object.tlsSize) {
      // The template's address in the loaded image, so later threads can copy it from the process's
      // own memory.
      for (const auto &phdr : object.phdrs) {
        if (phdr.p_type == PT_TLS) {
          module.tlsImage = object.base + phdr.p_vaddr;
          break;
        }
      }

      // How far this object's storage extends from the thread pointer, on whichever side the
      // architecture places it. The maximum is how much space each thread must allocate.
      auto reach = kTlsAboveThreadPointer ? static_cast<uint64_t>(object.tlsOffset) + object.tlsSize
                                          : static_cast<uint64_t>(-object.tlsOffset);

      table->tlsInitialSize = reach > table->tlsInitialSize ? reach : table->tlsInitialSize;
      table->tlsAlign = object.tlsAlign > table->tlsAlign ? object.tlsAlign : table->tlsAlign;
      table->tlsSlots = object.tlsIndex >= table->tlsSlots ? object.tlsIndex + 1 : table->tlsSlots;
    }
  }

  // Read while still mapped, since closing the reservation below unmaps it.
  auto count = table->count;
  auto initial = table->tlsInitialSize;
  auto slots = table->tlsSlots;

  mapAt(vmar, start, extent, desktop::MemoryPermissions::kRead, pageset, 0);

  // Read-only in the process and unmapped here on exit. Nothing in the process writes it, and this
  // process is done with it once it is logged.
  address = start;
  desktop::base::logDebug(
      "  %llu modules at %llx: %llu bytes of thread-local storage in %llu slots.",
      static_cast<unsigned long long>(count), static_cast<unsigned long long>(start),
      static_cast<unsigned long long>(initial), static_cast<unsigned long long>(slots));

  return vmar;
}
} // namespace desktop::loader
