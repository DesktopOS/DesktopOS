/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Dynamic objects
 *   Desktop Loader
 **********************************************************/
#include "dynamic.h"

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

namespace loader {
namespace {

uintptr_t alignDown(uintptr_t value) { return value & ~(kPageSize - 1); }
uintptr_t alignUp(uintptr_t value) { return alignDown(value + kPageSize - 1); }

// The hash a GNU hash table is keyed by. Five bytes of history and a multiply, which is the whole
// of it; the value matters only in that both sides compute it the same way.
uint32_t hashName(const char *name) {
  uint32_t hash = 5381;
  for (auto cursor = name; *cursor; ++cursor) {
    hash = (hash << 5) + hash + static_cast<uint8_t>(*cursor);
  }

  return hash;
}

// Finds a name in one object, or null.
//
// A GNU hash table is a Bloom filter, a bucket array and a chain array. The filter is what makes
// this cheap across a graph: a name that is not here at all is usually refused by two bit tests
// rather than by walking a chain, and most lookups against most objects are that case.
const Elf64_Sym *lookupIn(const Object &object, const char *name, uint32_t hash) {
  auto buckets = object.hash[0];
  auto firstSymbol = object.hash[1];
  auto filterWords = object.hash[2];
  auto filterShift = object.hash[3];

  if (!buckets) {
    return nullptr;
  }

  auto filter = reinterpret_cast<const uint64_t *>(object.hash + 4);
  auto word = filter[(hash / 64) % filterWords];
  auto mask = (uint64_t{1} << (hash % 64)) | (uint64_t{1} << ((hash >> filterShift) % 64));

  // Both bits or the name is certainly absent. One bit set is what a different name that happened
  // to share a bit leaves, which is why this proves absence and not presence.
  if ((word & mask) != mask) {
    return nullptr;
  }

  auto bucket = reinterpret_cast<const uint32_t *>(filter + filterWords);
  auto chain = bucket + buckets;

  auto index = bucket[hash % buckets];
  if (index < firstSymbol) {
    return nullptr;
  }

  for (;;) {
    auto entry = chain[index - firstSymbol];

    // The low bit is the end-of-chain marker rather than part of the hash, so it is masked out of
    // both sides rather than compared.
    if (((entry | 1) == (hash | 1))) {
      const auto &symbol = object.symbols[index];
      if (!strcmp(object.strings + symbol.st_name, name)) {
        return &symbol;
      }
    }

    if (entry & 1) {
      return nullptr;
    }

    ++index;
  }
}

// What a name resolves to across the whole graph.
//
// The search order is the executable first and then its dependencies, which is the order that makes
// a definition in the program win over one in a library. `objects` is held in initialisation order
// -- dependencies first -- so this walks it backwards.
//
// A symbol that is undefined in an object is not a definition of it: an object referring to a name
// it does not have is exactly what is being resolved here.
const Elf64_Sym *resolve(const std::vector<Object> &objects, const char *name,
                         const Object *&definer, const Object *skip = nullptr) {
  auto hash = hashName(name);

  for (auto i = objects.size(); i-- > 0;) {
    const auto &object = objects[i];
    if (&object == skip) {
      continue;
    }

    auto symbol = lookupIn(object, name, hash);
    if (symbol && (symbol->st_shndx != SHN_UNDEF)) {
      definer = &object;
      return symbol;
    }
  }

  return nullptr;
}

// Reads the dynamic section of an object whose headers have already been found, filling in
// everything the tables say. False if a tag points somewhere no PT_LOAD covers, which is an object
// describing itself wrongly rather than one this cannot handle.
bool readDynamic(Object &object, const Elf64_Phdr *dynamic) {
  auto entries = static_cast<const Elf64_Dyn *>(object.at(dynamic->p_vaddr));
  if (!entries) {
    desktop::base::logError("%s has a dynamic section outside its own segments.",
                            object.name.c_str());
    return false;
  }

  // Two passes, because DT_NEEDED and DT_SONAME are offsets into the string table and the tag that
  // says where that is may come after them. Nothing else here depends on anything else.
  const char *strings = nullptr;
  for (auto entry = entries; entry->d_tag != DT_NULL; ++entry) {
    if (entry->d_tag == DT_STRTAB) {
      strings = static_cast<const char *>(object.at(entry->d_un.d_ptr));
    }
  }

  if (!strings) {
    desktop::base::logError("%s has no string table.", object.name.c_str());
    return false;
  }

  object.strings = strings;

  for (auto entry = entries; entry->d_tag != DT_NULL; ++entry) {
    auto address = entry->d_un.d_ptr;

    switch (entry->d_tag) {
    case DT_STRSZ:
      object.stringSize = entry->d_un.d_val;
      break;

    case DT_SYMTAB:
      object.symbols = static_cast<const Elf64_Sym *>(object.at(address));
      break;

    case DT_GNU_HASH:
      object.hash = static_cast<const uint32_t *>(object.at(address));
      break;

    case DT_RELA:
      object.relocations = static_cast<const Elf64_Rela *>(object.at(address));
      break;

    case DT_RELASZ:
      object.relocationCount = entry->d_un.d_val / sizeof(Elf64_Rela);
      break;

    // The leading run of the table that is relative. Those need no symbol, so knowing
    // where they stop is what lets the majority of the work skip the lookup entirely.
    case DT_RELACOUNT:
      object.relativeCount = entry->d_un.d_val;
      break;

    case DT_JMPREL:
      object.pltRelocations = static_cast<const Elf64_Rela *>(object.at(address));
      break;

    case DT_PLTRELSZ:
      object.pltRelocationCount = entry->d_un.d_val / sizeof(Elf64_Rela);
      break;

    case DT_INIT_ARRAY:
      object.initArray = address;
      break;

    case DT_INIT_ARRAYSZ:
      object.initCount = entry->d_un.d_val / sizeof(uintptr_t);
      break;

    case DT_SONAME:
      // What the object calls itself, which is what a DT_NEEDED elsewhere will say. It wins over
      // the archive entry it was found under, those being the same thing today and not necessarily
      // tomorrow.
      object.name = strings + entry->d_un.d_val;
      break;

    case DT_NEEDED:
      object.needed.emplace_back(strings + entry->d_un.d_val);
      break;

    default:
      break;
    }
  }

  if (!object.symbols || !object.hash) {
    desktop::base::logError("%s has no symbol table to resolve against.", object.name.c_str());
    return false;
  }

  return true;
}

// Reads an object's headers out of wherever it was found: what it is, where its segments want to
// be, and what it says about itself.
bool readObject(const Located &image, const char *name, Object &object) {
  const auto &payload = image.payload;
  object.name = name;
  object.payload = payload;
  object.pages = image.pages;

  if (payload.size < sizeof(Elf64_Ehdr)) {
    desktop::base::logError("%s is too small to be an object.", name);
    return false;
  }

  auto header = static_cast<const Elf64_Ehdr *>(payload.data);
  if (memcmp(header->e_ident, ELFMAG, SELFMAG) != 0 || (header->e_ident[EI_CLASS] != ELFCLASS64) ||
      (header->e_ident[EI_DATA] != ELFDATA2LSB) || (header->e_machine != kElfMachine)) {
    desktop::base::logError("%s is not a little-endian 64-bit %s object.", name, kElfMachineName);
    return false;
  }

  // ET_EXEC says where it goes and is loaded there; ET_DYN is placed. Nothing else is a thing this
  // can build a process out of.
  if ((header->e_type != ET_EXEC) && (header->e_type != ET_DYN)) {
    desktop::base::logError("%s is neither an executable nor a shared object (type %hu).", name,
                            header->e_type);
    return false;
  }

  object.executable = header->e_type == ET_EXEC;

  if (header->e_phentsize != sizeof(Elf64_Phdr)) {
    desktop::base::logError("%s has program headers of the wrong size.", name);
    return false;
  }

  auto table = static_cast<size_t>(header->e_phnum) * sizeof(Elf64_Phdr);
  if ((header->e_phoff >= payload.size) || (table > payload.size - header->e_phoff)) {
    desktop::base::logError("%s has program headers outside itself.", name);
    return false;
  }

  object.phdrs = reinterpret_cast<const Elf64_Phdr *>(static_cast<const uint8_t *>(payload.data) +
                                                      header->e_phoff);
  object.phdrCount = header->e_phnum;

  // How much address space the object occupies, which is what has to be reserved for it before any
  // of it can be placed. Measured from zero rather than from the lowest segment, so that an
  // executable's bias stays zero and a shared object's span covers the gap its first segment
  // leaves.
  const Elf64_Phdr *dynamic = nullptr;
  for (size_t i = 0; i < object.phdrCount; ++i) {
    const auto &phdr = object.phdrs[i];

    if (phdr.p_type == PT_DYNAMIC) {
      dynamic = &phdr;
      continue;
    }

    if (phdr.p_type == PT_TLS) {
      object.tlsImage = static_cast<const uint8_t *>(payload.data) + phdr.p_offset;
      object.tlsImageSize = phdr.p_filesz;
      object.tlsSize = phdr.p_memsz;
      object.tlsAlign = phdr.p_align ? phdr.p_align : 1;
      continue;
    }

    if (phdr.p_type != PT_LOAD) {
      continue;
    }

    auto end = phdr.p_vaddr + phdr.p_memsz;
    object.span = end > object.span ? end : object.span;
  }

  if (!object.span) {
    desktop::base::logError("%s has nothing to load.", name);
    return false;
  }

  if (!dynamic) {
    desktop::base::logError("%s has no dynamic section, so nothing here can link it.", name);
    return false;
  }

  return readDynamic(object, dynamic);
}
} // namespace

const void *Object::at(uintptr_t address) const {
  for (size_t i = 0; i < phdrCount; ++i) {
    const auto &phdr = phdrs[i];
    if (phdr.p_type != PT_LOAD) {
      continue;
    }

    // Against the file size rather than the memory size: what is being asked for is bytes to read,
    // and the part of a segment past its file content is zeroes that are not in the file at all.
    if ((address >= phdr.p_vaddr) && (address - phdr.p_vaddr < phdr.p_filesz)) {
      return static_cast<const uint8_t *>(payload.data) + phdr.p_offset + (address - phdr.p_vaddr);
    }
  }

  return nullptr;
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

  // Breadth first from the executable, which is what puts a dependency after whatever needed it.
  // The list is reversed at the end, so that initialising it in order runs a dependency before its
  // dependent -- which is the only ordering guarantee there is, and the reason nothing may have a
  // constructor that reads a global in another object.
  objects.push_back(std::move(root));

  for (size_t i = 0; i < objects.size(); ++i) {
    // By value, because loading below can grow the vector and move what a reference named.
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

      // By the name the object asked for, in whatever the caller said its libraries are kept in:
      // the archive for a program the system starts with, and a directory of the namespace for one
      // loaded off a volume. A soname is the whole of what a DT_NEEDED says either way.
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

  // Dependencies first. The executable was found first and is initialised last, which is what the
  // reversal is for.
  for (size_t i = 0, j = objects.size() - 1; i < j; ++i, --j) {
    std::swap(objects[i], objects[j]);
  }

  return true;
}

namespace {

// A writable range of the process being built, and this process's view of the same pages.
//
// Relocations are written through the second. The pages are a pageset of their own, mapped here in
// order to be filled and mapped there once they are, so patching them is patching ordinary memory
// this process owns rather than reaching into a process that has not started.
// Move only, the two owned handles being what makes it so, and held in a vector that moves them
// about. What that buys is the error paths: a graph that fails to place or to relocate part way
// through gives back every pageset and scratch reservation it had made, which the spans going out
// of scope is.
struct Span {
  uintptr_t start = 0;
  uintptr_t limit = 0;
  uintptr_t scratch = 0;
  desktop::MemoryPermissions permissions = desktop::MemoryPermissions::kReadWrite;

  // The reservation in the process being built, which is what the pages are finally mapped into.
  // Borrowed: it belongs to the caller's list, which outlives every span.
  desktop::base::VmarRef vmar;

  // The pages, and the reservation here that held them while they were filled. Both are this
  // process's own and go as each span is handed over.
  desktop::base::Pageset pageset;
  desktop::base::Vmar scratchVmar;
};

// Everything placed so far, and where to write to reach a given address in it.
struct Placement {
  std::vector<Span> spans;

  void *write(uintptr_t address, size_t size) const {
    for (const auto &span : spans) {
      // The second test before the subtraction in the third. An address past the end would
      // otherwise wrap it to something enormous, and every size would fit in that.
      if ((address >= span.start) && (address < span.limit) && (size <= span.limit - address)) {
        return reinterpret_cast<void *>(span.scratch + (address - span.start));
      }
    }

    return nullptr;
  }
};

// Named separately from VmarRef::map because everything here names the address it wants, which that
// call takes last so that a caller with nowhere in mind can leave it off.
void mapAt(desktop::base::VmarRef vmar, uintptr_t address, size_t size,
           desktop::MemoryPermissions permissions, desktop::base::PagesetRef pageset,
           size_t offset) {
  vmar.map(pageset, size, permissions, desktop::MemoryCache::kWriteBack, offset, address);
}

// Puts one object's segments where they go.
//
// The read-only and read-execute ones are windows onto the pageset the object came in, shared with
// every other process built from the same image and needing no copy, which is correct only because
// none of these objects relocates anything outside a writable segment. The writable ones become
// pagesets of their own, filled here with the file's bytes and left mapped so that relocation can
// patch them.
void placeObject(desktop::base::VmarRef vmar, const Object &object, Placement &placement) {
  for (size_t i = 0; i < object.phdrCount; ++i) {
    const auto &phdr = object.phdrs[i];
    if (phdr.p_type != PT_LOAD) {
      continue;
    }

    auto address = object.base + phdr.p_vaddr;
    auto start = alignDown(address);
    auto limit = alignUp(address + phdr.p_memsz);

    // A segment has to begin at the same distance into a page as it does into the file, or no
    // mapping can show it where it belongs.
    if ((phdr.p_vaddr % kPageSize) != (phdr.p_offset % kPageSize)) {
      desktop::base::logError("%s segment %llu is not congruent with its place in the file.",
                              object.name.c_str(), static_cast<unsigned long long>(i));
      throw desktop::InvalidFormatException();
    }

    if (!(phdr.p_flags & PF_W)) {
      mapAt(vmar, start, limit - start,
            (phdr.p_flags & PF_X) ? desktop::MemoryPermissions::kReadExecute
                                  : desktop::MemoryPermissions::kRead,
            object.pages, object.payload.offset + alignDown(phdr.p_offset));
      continue;
    }

    auto extent = limit - start;

    Span span;
    span.start = start;
    span.limit = limit;
    span.permissions = (phdr.p_flags & PF_X) ? desktop::MemoryPermissions::kReadWriteExecute
                                             : desktop::MemoryPermissions::kReadWrite;
    span.vmar = vmar;

    span.pageset = desktop::base::Pageset::create(extent);
    span.pageset.alloc(0, extent);

    // Somewhere here to fill it from, since a pageset is pages rather than addresses.
    span.scratchVmar = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, extent);
    span.scratch = span.scratchVmar.start();
    mapAt(span.scratchVmar, span.scratch, extent, desktop::MemoryPermissions::kReadWrite,
          span.pageset, 0);

    // The file's bytes at the offset they belong at within the page range. Whatever the pageset
    // produced beyond them is already zero, which is what the part of a segment past its file
    // content has to be.
    memcpy(reinterpret_cast<void *>(span.scratch + (address - start)),
           static_cast<const uint8_t *>(object.payload.data) + phdr.p_offset, phdr.p_filesz);

    placement.spans.push_back(std::move(span));
  }
}

// What a thread-local descriptor's function pointer is bound to. It is in the base library, which
// every dynamically linked program here is bound against, and it is named rather than found by any
// other means because the loader and the library have to agree on exactly one thing: what answers a
// descriptor.
constexpr const char *kTlsDescriptorResolver = "__desktop_tlsdesc_static";

// Applies one object's relocations, writing through the placement rather than into the process.
void relocateObject(const std::vector<Object> &objects, const Object &object,
                    const Placement &placement, size_t &applied, size_t &unresolved) {
  auto apply = [&](const Elf64_Rela &entry, bool knownRelative) {
    auto type = ELF64_R_TYPE(entry.r_info);
    auto address = object.base + entry.r_offset;

    // Every relocation these objects carry lands in a writable segment. One that does not is an
    // object this cannot load the way it is being loaded, and is worth saying so rather than
    // patching something that is about to be mapped read-only.
    auto at = [&](size_t size) {
      auto target = placement.write(address, size);
      if (!target) {
        desktop::base::logError("%s has a relocation at %llx, which is not in a writable segment.",
                                object.name.c_str(),
                                static_cast<unsigned long long>(entry.r_offset));
        throw desktop::InvalidFormatException();
      }

      return target;
    };

    if (knownRelative || (type == kRelocationRelative)) {
      *reinterpret_cast<uint64_t *>(at(sizeof(uint64_t))) = object.base + entry.r_addend;
      ++applied;
      return;
    }

    const Object *definer = nullptr;
    const Elf64_Sym *symbol = nullptr;
    auto index = ELF64_R_SYM(entry.r_info);

    if (index) {
      auto name = object.strings + object.symbols[index].st_name;

      // A copy takes its value from somewhere else by definition: the executable has room for the
      // object in its own memory and the definition being copied is the library's. Searching itself
      // would find the room it just made and copy it onto itself.
      symbol = resolve(objects, name, definer, type == kRelocationCopy ? &object : nullptr);

      // A weak reference that nothing defines is zero, which is what makes it possible to ask
      // whether something is there.
      //
      // A strong one that nothing defines is counted rather than refused, and also becomes zero. A
      // graph rooted at a library is legitimately incomplete -- what completes it is the
      // executable, which is where the runtime the C library asks for lives -- so the only honest
      // thing to do before there is one is to say how many names went unanswered. Calling through
      // such a slot faults, which is what a name that was never there has always done.
      if (!symbol && (ELF64_ST_BIND(object.symbols[index].st_info) != STB_WEAK)) {
        ++unresolved;
      }
    }

    // What a non-PIE executable does about a data object a library defines: the linker gave it room
    // of its own and every reference, the library's included, is bound to that room. Which is what
    // keeps there being one std::cout and one typeinfo for a type -- an identity RTTI compares by
    // address, so two would be two types.
    //
    // The bytes come from the placement where the definition is in writable memory and has already
    // been relocated, and from the file where it is not, a read-only segment being loaded as it was
    // written.
    if (type == kRelocationCopy) {
      if (!symbol) {
        desktop::base::logWarning("%s copies a symbol nothing defines.", object.name.c_str());
        throw desktop::NotFoundException();
      }

      auto target = at(symbol->st_size);

      auto source = placement.write(definer->base + symbol->st_value, symbol->st_size);
      if (!source) {
        source = const_cast<void *>(definer->at(symbol->st_value));
      }

      if (!source) {
        desktop::base::logInfo("%s copies a symbol whose definition is nowhere readable.",
                               object.name.c_str());
        throw desktop::InvalidFormatException();
      }

      memcpy(target, source, symbol->st_size);
      ++applied;
      return;
    }

    // Where a thread-local symbol sits relative to the thread pointer, which is what both of the
    // forms below are asking for. No symbol means this object's own storage rather than nothing: a
    // thread-local that nothing outside can name still lives somewhere, and where it lives is here.
    auto threadOffset = [&] {
      auto owner = symbol ? definer : &object;
      return owner->tlsOffset + static_cast<intptr_t>(symbol ? symbol->st_value : 0) +
             entry.r_addend;
    };

    // A descriptor is two words rather than one, so it is taken as a pair: a function for the
    // program to call and the argument it is called with. Every object here is in the initial set
    // and none is loaded afterwards, so the offset is known now and the function that returns it is
    // the two-instruction one in the base library.
    if (type == kRelocationTlsDescriptor) {
      auto descriptor = reinterpret_cast<uint64_t *>(at(2 * sizeof(uint64_t)));

      const Object *resolverDefiner = nullptr;
      auto resolver = resolve(objects, kTlsDescriptorResolver, resolverDefiner);
      if (!resolver) {
        desktop::base::logWarning("%s wants thread-local descriptors and nothing defines %s.",
                                  object.name.c_str(), kTlsDescriptorResolver);
        throw desktop::NotFoundException();
      }

      descriptor[0] = resolverDefiner->base + resolver->st_value;
      descriptor[1] = static_cast<uint64_t>(threadOffset());
      ++applied;
      return;
    }

    auto value = reinterpret_cast<uint64_t *>(at(sizeof(uint64_t)));

    switch (type) {
    case kRelocationAbsolute:
      *value = (symbol ? definer->base + symbol->st_value : 0) + entry.r_addend;
      break;

    case kRelocationGlobalData:
    case kRelocationJumpSlot:
      *value = symbol ? definer->base + symbol->st_value : 0;
      break;

    // Which object's thread-local block the symbol is in. mlibc treats this as opaque -- it is a
    // SharedObject * it never dereferences -- so it is the index of the object's slot in the
    // thread's vector, which is what makes finding it later a subscript.
    case kRelocationTlsModule:
      // Writing the slot that belongs to nothing instead would resolve every access to an
      // unnamed thread-local against a null block.
      *value = static_cast<uint64_t>(symbol ? definer->tlsIndex : object.tlsIndex);
      break;

    // And where in that block. A thread-local symbol's value is already an offset within its own
    // object's segment, so nothing about where the object was placed comes into it.
    case kRelocationTlsOffset:
      *value = (symbol ? symbol->st_value : 0) + entry.r_addend;
      break;

    // The same question the descriptor above answers, asked by an object that knew at link time
    // that its block would be in the initial set and so needs no function call to find it.
    case kRelocationTlsPointer:
      *value = static_cast<uint64_t>(threadOffset());
      break;

    default:
      desktop::base::logInfo("%s has a relocation of type %llu, which this does not apply.",
                             object.name.c_str(), static_cast<unsigned long long>(type));
      throw desktop::InvalidFormatException();
    }

    ++applied;
  };

  // The leading run named by DT_RELACOUNT is all relative, and is most of the table.
  // Saying so here is what keeps the symbol lookup off the majority of the work.
  for (size_t i = 0; i < object.relocationCount; ++i) {
    apply(object.relocations[i], i < object.relativeCount);
  }

  for (size_t i = 0; i < object.pltRelocationCount; ++i) {
    apply(object.pltRelocations[i], false);
  }
}
} // namespace

void loadGraph(desktop::base::AddressSpaceRef space, std::vector<Object> &objects,
               std::vector<desktop::base::Vmar> &reservations, uintptr_t &entryPoint) {
  DESKTOP_TRACE_SCOPE(desktop::TraceCategory::kLoader, "loadGraph");
  Placement placement;

  // Thread-local blocks first, and in an order of their own: the executable's block comes before
  // every library's, whatever the dependency order below is.
  //
  // That is not a preference. A program is linked non-position-independent, so its own
  // thread-locals are local-exec and the linker has already resolved them against the offset the
  // ABI gives the first block. There is no relocation left here to correct them with, so putting
  // the block anywhere else is silently reading and writing somebody else's storage.
  //
  // Which side of the thread pointer the blocks are on, and how much room is reserved at it before
  // the first one, is the architecture's -- see arch/<cpu_family>/machine.h. Slot zero is left
  // alone either way: a thread's vector entry of zero is what an object with no thread-local
  // storage relocates to.
  size_t tlsIndex = 1;
  uint64_t tlsExtent = kTlsReserved;

  auto assignTls = [&](Object &object) {
    if (!object.tlsSize) {
      return;
    }

    object.tlsIndex = tlsIndex++;
    auto align = object.tlsAlign ? object.tlsAlign : 1;

    if (kTlsAboveThreadPointer) {
      // Each block begins where the last one ended, rounded up to what it asked for.
      tlsExtent = (tlsExtent + align - 1) & ~(align - 1);
      object.tlsOffset = static_cast<intptr_t>(tlsExtent);
      tlsExtent += object.tlsSize;
    } else {
      // Each block ends where the last one began, so the size is added first and the offset is the
      // running total negated.
      tlsExtent += object.tlsSize;
      tlsExtent = (tlsExtent + align - 1) & ~(align - 1);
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

  // Where everything goes, decided before anything is placed: a relocation in the first object can
  // name a symbol in the last, so every base has to be known before any of them is used.
  //
  // Reservations stay parallel to `objects`, because placeObject below pairs them by index. What
  // the two passes change is only the order the addresses are claimed in.
  reservations.resize(objects.size());

  auto reserve = [&](size_t index) {
    auto &object = objects[index];

    // An executable is placed where it says; a shared object wherever there is room, which is what
    // zero asks vmarReserve for.
    uintptr_t start = 0;
    if (object.executable) {
      for (size_t i = 0; i < object.phdrCount; ++i) {
        if (object.phdrs[i].p_type == PT_LOAD) {
          start = alignDown(object.phdrs[i].p_vaddr);
          break;
        }
      }
    }

    // Either way the reservation is what holds those addresses for as long as the process lives.
    auto reservation =
        desktop::base::Vmar::reserve(space, alignUp(object.span) - alignDown(start), start);

    start = reservation.start();
    object.base = object.executable ? 0 : start;
    reservations[index] = std::move(reservation);

    if (object.executable) {
      auto header = static_cast<const Elf64_Ehdr *>(object.payload.data);
      entryPoint = object.base + header->e_entry;
    }
  };

  // The executable first, wherever it sits in the list.
  //
  // It is the only object with no choice about its address, and this list is in initialisation
  // order -- dependencies first, the executable last -- so following it here would hand out address
  // space from the bottom of the arena to every library before the one thing that cannot move got
  // to ask. That works for exactly as long as the libraries are smaller than the address an
  // executable is linked at, and stops working the moment they are not: the arena begins at 0x10000
  // and a program is linked at 0x400000, so four megabytes of shared objects is the whole margin.
  // What it fails as is "the specified object already exists" out of a reservation, which says
  // nothing about libraries being large.
  //
  // Claiming the fixed address before the movable ones is what makes the margin irrelevant.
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

  desktop::base::traceBegin(desktop::TraceCategory::kLoader, "placeObjects");
  for (size_t i = 0; i < objects.size(); ++i) {
    placeObject(reservations[i], objects[i], placement);
  }
  desktop::base::traceEnd(desktop::TraceCategory::kLoader, "placeObjects");

  DESKTOP_TRACE_SCOPE(desktop::TraceCategory::kLoader, "relocateObjects");

  size_t applied = 0;
  size_t unresolved = 0;
  for (const auto &object : objects) {
    size_t each = 0;
    size_t missing = 0;
    relocateObject(objects, object, placement, each, missing);
    desktop::base::traceCounter(desktop::TraceCategory::kLoader, "relocations", each);

    // One call rather than three, because a log line is a line and its parts have to arrive
    // together. The clause about unanswered names is built here and is empty when there are none.
    char unanswered[64] = {};
    if (missing) {
      snprintf(unanswered, sizeof(unanswered), ", %llu names unanswered",
               static_cast<unsigned long long>(missing));
    }

    desktop::base::logDebug("  %s at %llx: %llu relocations applied%s.", object.name.c_str(),
                            static_cast<unsigned long long>(object.base),
                            static_cast<unsigned long long>(each), unanswered);
    applied += each;
    unresolved += missing;
  }

  // And only now into the process, so that it never sees a page that has not been bound.
  //
  // The scratch mappings go as each one is handed over, which is what stops this process from being
  // able to write to a program it has finished building.
  for (auto &span : placement.spans) {
    mapAt(span.vmar, span.start, span.limit - span.start, span.permissions, span.pageset, 0);

    // Given up here rather than left to the end of the scope, because the point of doing it as each
    // span is handed over is that this process loses its writable view of a program it has
    // finished. reset() rather than close(): a hand-over that raised is already being reported, and
    // a second failure from letting go of what it no longer needs would replace it with worse news.
    span.scratchVmar.reset();
    span.pageset.reset();
  }

  // The parts the linker needed writable only while they were being relocated become read-only
  // once every object is in place. A RELRO header need not begin or end on a page boundary, while
  // protection does, so the pages it touches are the range protected -- the linker lays the image
  // out with anything that must remain writable on the following page.
  //
  // This happens after every mapping above because a RELRO range may cross adjacent mappings. The
  // process has no thread yet, so it cannot observe the interval between mapping and protection.
  for (size_t i = 0; i < objects.size(); ++i) {
    const auto &object = objects[i];

    for (size_t j = 0; j < object.phdrCount; ++j) {
      const auto &phdr = object.phdrs[j];
      if ((phdr.p_type != PT_GNU_RELRO) || !phdr.p_memsz) {
        continue;
      }

      auto start = alignDown(object.base + phdr.p_vaddr);
      auto limit = alignUp(object.base + phdr.p_vaddr + phdr.p_memsz);
      reservations[i].protect(start, limit - start, desktop::MemoryPermissions::kRead);
    }
  }

  desktop::base::logDebug(
      "Placed %llu objects and applied %llu relocations, %llu names unanswered.",
      static_cast<unsigned long long>(objects.size()), static_cast<unsigned long long>(applied),
      static_cast<unsigned long long>(unresolved));
}

desktop::base::Vmar placeModules(desktop::base::AddressSpaceRef space,
                                 const std::vector<Object> &objects, uintptr_t &address) {
  // The names go after the table, in the same page, so that one mapping carries the whole of it and
  // a name is reachable from the process rather than being a pointer into the loader.
  size_t names = 0;
  for (const auto &object : objects) {
    names += object.name.size() + 1;
  }

  auto header = sizeof(desktop::base::Modules) + objects.size() * sizeof(desktop::base::Module);
  auto extent = alignUp(header + names);

  auto pageset = desktop::base::Pageset::create(extent);
  pageset.alloc(0, extent);

  // Where it will be read, decided before it is written: the table names its own strings, and an
  // address in it has to be the one the process will see rather than the one here.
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
    module.phdrCount = object.phdrCount;
    module.initArray = object.initArray ? object.base + object.initArray : 0;
    module.initCount = object.initCount;

    // The program headers as the process sees them, which is not where they were read from and is
    // not the file offset the header gives either. An executable maps file offset zero at its link
    // address, so the two differ by exactly the thing that has to be worked out here.
    //
    // PT_PHDR says the answer outright. Without one, the headers are wherever the segment covering
    // their file offset put them.
    auto header64 = static_cast<const Elf64_Ehdr *>(object.payload.data);
    module.phdrs = 0;

    for (size_t j = 0; j < object.phdrCount; ++j) {
      const auto &phdr = object.phdrs[j];
      if (phdr.p_type == PT_PHDR) {
        module.phdrs = object.base + phdr.p_vaddr;
        break;
      }

      if ((phdr.p_type == PT_LOAD) && (header64->e_phoff >= phdr.p_offset) &&
          (header64->e_phoff - phdr.p_offset < phdr.p_filesz)) {
        module.phdrs = object.base + phdr.p_vaddr + (header64->e_phoff - phdr.p_offset);
      }
    }

    if (!module.phdrs) {
      desktop::base::logError(
          "%s does not load its own program headers, which nothing could then walk.",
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
    module.tlsOffset = object.tlsOffset;
    module.tlsIndex = object.tlsIndex;

    if (object.tlsSize) {
      // Where the template is in the loaded image, so that a thread built later can copy it without
      // anything but the process's own memory.
      for (size_t j = 0; j < object.phdrCount; ++j) {
        if (object.phdrs[j].p_type == PT_TLS) {
          module.tlsImage = object.base + object.phdrs[j].p_vaddr;
          break;
        }
      }

      // How far from the thread pointer this object's storage reaches, on whichever side of it the
      // architecture puts the blocks. The largest of them is how much room a thread has to make.
      auto reach = kTlsAboveThreadPointer ? static_cast<uint64_t>(object.tlsOffset) + object.tlsSize
                                          : static_cast<uint64_t>(-object.tlsOffset);

      table->tlsInitialSize = reach > table->tlsInitialSize ? reach : table->tlsInitialSize;
      table->tlsAlign = object.tlsAlign > table->tlsAlign ? object.tlsAlign : table->tlsAlign;
      table->tlsSlots = object.tlsIndex >= table->tlsSlots ? object.tlsIndex + 1 : table->tlsSlots;
    }
  }

  // Read while it is still reachable. Closing the reservation below takes the mapping with it, so
  // what is said about the table afterwards has to have been read from it before.
  auto count = table->count;
  auto initial = table->tlsInitialSize;
  auto slots = table->tlsSlots;

  mapAt(vmar, start, extent, desktop::MemoryPermissions::kRead, pageset, 0);

  // Read-only over there and gone from here on the way out. Nothing in the process writes it, and
  // this process has no further use for it once it has been said.
  address = start;
  desktop::base::logDebug(
      "  %llu modules at %llx: %llu bytes of thread-local storage in %llu slots.",
      static_cast<unsigned long long>(count), static_cast<unsigned long long>(start),
      static_cast<unsigned long long>(initial), static_cast<unsigned long long>(slots));

  return vmar;
}
} // namespace loader
