/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Dynamic objects
 *   Desktop Loader
 **********************************************************/
#include "dynamic.h"

#include <stdio.h>
#include <string.h>

namespace loader {
namespace {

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
} // namespace loader
