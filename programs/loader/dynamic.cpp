/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Dynamic objects
 *   Desktop Loader
 **********************************************************/
#include "dynamic.h"

#include <base/handle.h>
#include <base/module.h>
#include <base/pageset.h>
#include <base/vmar.h>
#include <desktop/types.h>
#include <stdio.h>
#include <string.h>

namespace loader {
namespace {

using desktop::SystemCallError;

bool failed(SystemCallError error) { return error != SystemCallError::kSuccess; }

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
    printf("%s has a dynamic section outside its own segments.\n", object.name.c_str());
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
    printf("%s has no string table.\n", object.name.c_str());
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

    // The leading run of the table that is R_X86_64_RELATIVE. Those need no symbol, so knowing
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
    printf("%s has no symbol table to resolve against.\n", object.name.c_str());
    return false;
  }

  return true;
}

// Reads an object's headers out of the archive: what it is, where its segments want to be, and what
// it says about itself.
bool readObject(const Payload &payload, const char *name, Object &object) {
  object.name = name;
  object.payload = payload;

  if (payload.size < sizeof(Elf64_Ehdr)) {
    printf("%s is too small to be an object.\n", name);
    return false;
  }

  auto header = static_cast<const Elf64_Ehdr *>(payload.base);
  if (memcmp(header->e_ident, ELFMAG, SELFMAG) || (header->e_ident[EI_CLASS] != ELFCLASS64) ||
      (header->e_ident[EI_DATA] != ELFDATA2LSB) || (header->e_machine != EM_X86_64)) {
    printf("%s is not a little-endian 64-bit x86 object.\n", name);
    return false;
  }

  // ET_EXEC says where it goes and is loaded there; ET_DYN is placed. Nothing else is a thing this
  // can build a process out of.
  if ((header->e_type != ET_EXEC) && (header->e_type != ET_DYN)) {
    printf("%s is neither an executable nor a shared object (type %hu).\n", name, header->e_type);
    return false;
  }

  object.executable = header->e_type == ET_EXEC;

  if (header->e_phentsize != sizeof(Elf64_Phdr)) {
    printf("%s has program headers of the wrong size.\n", name);
    return false;
  }

  auto table = static_cast<size_t>(header->e_phnum) * sizeof(Elf64_Phdr);
  if ((header->e_phoff >= payload.size) || (table > payload.size - header->e_phoff)) {
    printf("%s has program headers outside itself.\n", name);
    return false;
  }

  object.phdrs = reinterpret_cast<const Elf64_Phdr *>(static_cast<const uint8_t *>(payload.base) +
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
      object.tlsImage = static_cast<const uint8_t *>(payload.base) + phdr.p_offset;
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
    printf("%s has nothing to load.\n", name);
    return false;
  }

  if (!dynamic) {
    printf("%s has no dynamic section, so nothing here can link it.\n", name);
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
      return static_cast<const uint8_t *>(payload.base) + phdr.p_offset + (address - phdr.p_vaddr);
    }
  }

  return nullptr;
}

bool isDynamic(const Payload &payload) {
  if (payload.size < sizeof(Elf64_Ehdr)) {
    return false;
  }

  auto header = static_cast<const Elf64_Ehdr *>(payload.base);
  auto table = static_cast<size_t>(header->e_phnum) * sizeof(Elf64_Phdr);
  if ((header->e_phoff >= payload.size) || (table > payload.size - header->e_phoff)) {
    return false;
  }

  auto phdrs = reinterpret_cast<const Elf64_Phdr *>(static_cast<const uint8_t *>(payload.base) +
                                                    header->e_phoff);

  for (Elf64_Half i = 0; i < header->e_phnum; ++i) {
    if (phdrs[i].p_type == PT_DYNAMIC) {
      return true;
    }
  }

  return false;
}

bool resolveGraph(const void *archive, size_t archiveSize, const Payload &program,
                  const char *programName, std::vector<Object> &objects) {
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

      // By the name the object asked for. A soname is the whole of what a DT_NEEDED says, and with
      // no file system there is nowhere to look it up but the archive it came in.
      Payload payload{};
      if (!findPayload(archive, archiveSize, name.c_str(), payload)) {
        printf("The boot archive has no %s, which %s needs.\n", name.c_str(),
               objects[i].name.c_str());
        return false;
      }

      Object object;
      if (!readObject(payload, name.c_str(), object)) {
        return false;
      }

      if (object.executable) {
        printf("%s is an executable, which %s cannot need.\n", name.c_str(),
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
struct Span {
  uintptr_t start;
  uintptr_t limit;
  uintptr_t scratch;
  desktop::MemoryPermissions permissions;

  // The reservation in the process being built, which is what the pages are finally mapped into,
  // and the one here that held them while they were filled.
  desktop::VmarHandle vmar;
  desktop::PagesetHandle pageset;
  desktop::VmarHandle scratchVmar;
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

// Puts one object's segments where they go.
//
// The read-only and read-execute ones are windows onto the archive, shared with every other process
// built from the same image and needing no copy, which is correct only because none of these
// objects relocates anything outside a writable segment. The writable ones become pagesets of their
// own, filled here with the file's bytes and left mapped so that relocation can patch them.
SystemCallError placeObject(desktop::VmarHandle vmar, desktop::PagesetHandle archive,
                            const Object &object, Placement &placement) {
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
      printf("%s segment %llu is not congruent with its place in the file.\n", object.name.c_str(),
             static_cast<unsigned long long>(i));
      return SystemCallError::kBadFormat;
    }

    if (!(phdr.p_flags & PF_W)) {
      auto error = mapAt(vmar, start, limit - start,
                         (phdr.p_flags & PF_X) ? desktop::MemoryPermissions::kReadExecute
                                               : desktop::MemoryPermissions::kRead,
                         archive, object.payload.offset + alignDown(phdr.p_offset));
      if (failed(error)) {
        printf("Mapping %s segment %llu failed with %ld.\n", object.name.c_str(),
               static_cast<unsigned long long>(i), static_cast<long>(error));
        return error;
      }

      continue;
    }

    Span span{start, limit, 0, desktop::MemoryPermissions::kReadWrite, vmar, {}, {}};
    if (phdr.p_flags & PF_X) {
      span.permissions = desktop::MemoryPermissions::kReadWriteExecute;
    }

    auto extent = limit - start;

    auto error = desktop::base::pagesetCreate(extent, &span.pageset);
    if (!failed(error)) {
      error = desktop::base::pagesetAlloc(span.pageset, 0, extent);
    }

    // Somewhere here to fill it from, since a pageset is pages rather than addresses.
    if (!failed(error)) {
      error = desktop::base::vmarReserve(desktop::kCurrentAddressSpace, extent, &span.scratch,
                                         &span.scratchVmar);
    }

    if (!failed(error)) {
      error = mapAt(span.scratchVmar, span.scratch, extent, desktop::MemoryPermissions::kReadWrite,
                    span.pageset, 0);
    }

    if (failed(error)) {
      printf("Making room for %s segment %llu failed with %ld.\n", object.name.c_str(),
             static_cast<unsigned long long>(i), static_cast<long>(error));
      desktop::base::handleClose(span.scratchVmar);
      desktop::base::handleClose(span.pageset);
      return error;
    }

    // The file's bytes at the offset they belong at within the page range. Whatever the pageset
    // produced beyond them is already zero, which is what the part of a segment past its file
    // content has to be.
    memcpy(reinterpret_cast<void *>(span.scratch + (address - start)),
           static_cast<const uint8_t *>(object.payload.base) + phdr.p_offset, phdr.p_filesz);

    placement.spans.push_back(span);
  }

  return SystemCallError::kSuccess;
}

// Applies one object's relocations, writing through the placement rather than into the process.
SystemCallError relocateObject(const std::vector<Object> &objects, const Object &object,
                               const Placement &placement, size_t &applied, size_t &unresolved) {
  auto apply = [&](const Elf64_Rela &entry, bool knownRelative) -> SystemCallError {
    auto type = ELF64_R_TYPE(entry.r_info);
    auto address = object.base + entry.r_offset;

    // Every relocation these objects carry lands in a writable segment. One that does not is an
    // object this cannot load the way it is being loaded, and is worth saying so rather than
    // patching something that is about to be mapped read-only.
    auto at = [&](size_t size) -> void * {
      auto target = placement.write(address, size);
      if (!target) {
        printf("%s has a relocation at %llx, which is not in a writable segment.\n",
               object.name.c_str(), static_cast<unsigned long long>(entry.r_offset));
      }

      return target;
    };

    if (knownRelative || (type == R_X86_64_RELATIVE)) {
      auto target = at(sizeof(uint64_t));
      if (!target) {
        return SystemCallError::kBadFormat;
      }

      *reinterpret_cast<uint64_t *>(target) = object.base + entry.r_addend;
      ++applied;
      return SystemCallError::kSuccess;
    }

    const Object *definer = nullptr;
    const Elf64_Sym *symbol = nullptr;
    auto index = ELF64_R_SYM(entry.r_info);

    if (index) {
      auto name = object.strings + object.symbols[index].st_name;

      // A copy takes its value from somewhere else by definition: the executable has room for the
      // object in its own memory and the definition being copied is the library's. Searching itself
      // would find the room it just made and copy it onto itself.
      symbol = resolve(objects, name, definer, type == R_X86_64_COPY ? &object : nullptr);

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
    if (type == R_X86_64_COPY) {
      if (!symbol) {
        printf("%s copies a symbol nothing defines.\n", object.name.c_str());
        return SystemCallError::kNotFound;
      }

      auto target = at(symbol->st_size);
      if (!target) {
        return SystemCallError::kBadFormat;
      }

      auto source = placement.write(definer->base + symbol->st_value, symbol->st_size);
      if (!source) {
        source = const_cast<void *>(definer->at(symbol->st_value));
      }

      if (!source) {
        printf("%s copies a symbol whose definition is nowhere readable.\n", object.name.c_str());
        return SystemCallError::kBadFormat;
      }

      memcpy(target, source, symbol->st_size);
      ++applied;
      return SystemCallError::kSuccess;
    }

    auto target = at(sizeof(uint64_t));
    if (!target) {
      return SystemCallError::kBadFormat;
    }

    auto value = reinterpret_cast<uint64_t *>(target);

    switch (type) {
    case R_X86_64_64:
      *value = (symbol ? definer->base + symbol->st_value : 0) + entry.r_addend;
      break;

    case R_X86_64_GLOB_DAT:
    case R_X86_64_JUMP_SLOT:
      *value = symbol ? definer->base + symbol->st_value : 0;
      break;

    // Which object's thread-local block the symbol is in. mlibc treats this as opaque -- it is a
    // SharedObject * it never dereferences -- so it is the index of the object's slot in the
    // thread's vector, which is what makes finding it later a subscript.
    case R_X86_64_DTPMOD64:
      // No symbol means this object's own storage rather than nothing. A thread-local that nothing
      // outside can name still lives somewhere, and where it lives is here -- writing the slot that
      // belongs to nothing instead resolves every access to it against a null block.
      *value = static_cast<uint64_t>(symbol ? definer->tlsIndex : object.tlsIndex);
      break;

    // And where in that block. A thread-local symbol's value is already an offset within its own
    // object's segment, so nothing about where the object was placed comes into it.
    case R_X86_64_DTPOFF64:
      *value = (symbol ? symbol->st_value : 0) + entry.r_addend;
      break;

    default:
      printf("%s has a relocation of type %llu, which this does not apply.\n", object.name.c_str(),
             static_cast<unsigned long long>(type));
      return SystemCallError::kBadFormat;
    }

    ++applied;
    return SystemCallError::kSuccess;
  };

  // The leading run named by DT_RELACOUNT is all R_X86_64_RELATIVE, and is most of the table.
  // Saying so here is what keeps the symbol lookup off the majority of the work.
  for (size_t i = 0; i < object.relocationCount; ++i) {
    if (auto error = apply(object.relocations[i], i < object.relativeCount); failed(error)) {
      return error;
    }
  }

  for (size_t i = 0; i < object.pltRelocationCount; ++i) {
    if (auto error = apply(object.pltRelocations[i], false); failed(error)) {
      return error;
    }
  }

  return SystemCallError::kSuccess;
}
} // namespace

SystemCallError loadGraph(desktop::AddressSpaceHandle space, desktop::PagesetHandle archive,
                          std::vector<Object> &objects,
                          std::vector<desktop::VmarHandle> &reservations, uintptr_t &entryPoint) {
  Placement placement;

  // Where everything goes, decided before anything is placed: a relocation in the first object can
  // name a symbol in the last, so every base has to be known before any of them is used.
  //
  // The thread-local slots are assigned here too, and go downwards from the thread pointer, which
  // is where x86_64 puts them. Slot zero is left alone: a dynamic vector entry of zero is what an
  // object with no thread-local storage relocates to.
  size_t tlsIndex = 1;
  size_t tlsExtent = 0;

  for (auto &object : objects) {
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

    desktop::VmarHandle reservation;

    // An executable says where it goes; a shared object is placed wherever there is room. Either
    // way the reservation is what holds those addresses for as long as the process lives.
    auto error = desktop::base::vmarReserve(space, alignUp(object.span) - alignDown(start), &start,
                                            &reservation);
    if (failed(error)) {
      printf("Reserving %llu bytes for %s failed with %ld.\n",
             static_cast<unsigned long long>(object.span), object.name.c_str(),
             static_cast<long>(error));
      return error;
    }

    reservations.push_back(reservation);
    object.base = object.executable ? 0 : start;

    if (object.tlsSize) {
      object.tlsIndex = tlsIndex++;

      // Each block sits below the one before it, aligned as the object asked. The offset is
      // negative because the thread pointer is the top of the whole arrangement.
      tlsExtent += object.tlsSize;
      auto align = object.tlsAlign ? object.tlsAlign : 1;
      tlsExtent = (tlsExtent + align - 1) & ~(align - 1);
      object.tlsOffset = -static_cast<intptr_t>(tlsExtent);
    }

    if (object.executable) {
      auto header = static_cast<const Elf64_Ehdr *>(object.payload.base);
      entryPoint = object.base + header->e_entry;
    }
  }

  for (size_t i = 0; i < objects.size(); ++i) {
    if (auto error = placeObject(reservations[i], archive, objects[i], placement); failed(error)) {
      return error;
    }
  }

  size_t applied = 0;
  size_t unresolved = 0;
  for (const auto &object : objects) {
    size_t each = 0;
    size_t missing = 0;
    if (auto error = relocateObject(objects, object, placement, each, missing); failed(error)) {
      return error;
    }

    printf("  %s at %llx: %llu relocations applied", object.name.c_str(),
           static_cast<unsigned long long>(object.base), static_cast<unsigned long long>(each));

    if (missing) {
      printf(", %llu names unanswered", static_cast<unsigned long long>(missing));
    }

    printf(".\n");
    applied += each;
    unresolved += missing;
  }

  // And only now into the process, so that it never sees a page that has not been bound.
  //
  // The scratch mappings go as each one is handed over, which is what stops this process from being
  // able to write to a program it has finished building. RELRO is not honoured yet: a writable
  // segment stays writable, which leaves the tables it holds writable for the life of the process.
  for (auto &span : placement.spans) {
    auto error =
        mapAt(span.vmar, span.start, span.limit - span.start, span.permissions, span.pageset, 0);

    desktop::base::handleClose(span.scratchVmar);
    desktop::base::handleClose(span.pageset);

    if (failed(error)) {
      printf("Handing over %llx failed with %ld.\n", static_cast<unsigned long long>(span.start),
             static_cast<long>(error));
      return error;
    }
  }

  printf("Placed %llu objects and applied %llu relocations, %llu names unanswered.\n",
         static_cast<unsigned long long>(objects.size()), static_cast<unsigned long long>(applied),
         static_cast<unsigned long long>(unresolved));

  return SystemCallError::kSuccess;
}

SystemCallError placeModules(desktop::AddressSpaceHandle space, const std::vector<Object> &objects,
                             uintptr_t &address, desktop::VmarHandle &vmar) {
  // The names go after the table, in the same page, so that one mapping carries the whole of it and
  // a name is reachable from the process rather than being a pointer into the loader.
  size_t names = 0;
  for (const auto &object : objects) {
    names += object.name.size() + 1;
  }

  auto header = sizeof(desktop::base::Modules) + objects.size() * sizeof(desktop::base::Module);
  auto extent = alignUp(header + names);

  desktop::PagesetHandle pageset;
  auto error = desktop::base::pagesetCreate(extent, &pageset);
  if (!failed(error)) {
    error = desktop::base::pagesetAlloc(pageset, 0, extent);
  }

  // Where it will be read, decided before it is written: the table names its own strings, and an
  // address in it has to be the one the process will see rather than the one here.
  uintptr_t start = 0;
  if (!failed(error)) {
    error = desktop::base::vmarReserve(space, extent, &start, &vmar);
  }

  uintptr_t scratch = 0;
  desktop::VmarHandle scratchVmar;
  if (!failed(error)) {
    error =
        desktop::base::vmarReserve(desktop::kCurrentAddressSpace, extent, &scratch, &scratchVmar);
  }

  if (!failed(error)) {
    error = mapAt(scratchVmar, scratch, extent, desktop::MemoryPermissions::kReadWrite, pageset, 0);
  }

  if (failed(error)) {
    printf("Making room for the module table failed with %ld.\n", static_cast<long>(error));
    desktop::base::handleClose(scratchVmar);
    desktop::base::handleClose(pageset);
    return error;
  }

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
    auto header64 = static_cast<const Elf64_Ehdr *>(object.payload.base);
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
      printf("%s does not load its own program headers, which nothing could then walk.\n",
             object.name.c_str());
      desktop::base::handleClose(scratchVmar);
      desktop::base::handleClose(pageset);
      return SystemCallError::kBadFormat;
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

      auto below = static_cast<uint64_t>(-object.tlsOffset);
      table->tlsInitialSize = below > table->tlsInitialSize ? below : table->tlsInitialSize;
      table->tlsAlign = object.tlsAlign > table->tlsAlign ? object.tlsAlign : table->tlsAlign;
      table->tlsSlots = object.tlsIndex >= table->tlsSlots ? object.tlsIndex + 1 : table->tlsSlots;
    }
  }

  // Read while it is still reachable. Closing the reservation below takes the mapping with it, so
  // what is said about the table afterwards has to have been read from it before.
  auto count = table->count;
  auto initial = table->tlsInitialSize;
  auto slots = table->tlsSlots;

  error = mapAt(vmar, start, extent, desktop::MemoryPermissions::kRead, pageset, 0);

  // Read-only over there and gone from here. Nothing in the process writes it, and this process has
  // no further use for it once it has been said.
  desktop::base::handleClose(scratchVmar);
  desktop::base::handleClose(pageset);

  if (failed(error)) {
    printf("Handing over the module table failed with %ld.\n", static_cast<long>(error));
    return error;
  }

  address = start;
  printf("  %llu modules at %llx: %llu bytes of thread-local storage in %llu slots.\n",
         static_cast<unsigned long long>(count), static_cast<unsigned long long>(start),
         static_cast<unsigned long long>(initial), static_cast<unsigned long long>(slots));

  return SystemCallError::kSuccess;
}
} // namespace loader
