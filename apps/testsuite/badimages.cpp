/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Libraries whose tables lead outside their file
 *   Desktop Test Suite
 **********************************************************/
#include <algorithm>
#include <base/log.h>
#include <cstdint>
#include <cstring>
#include <dlfcn.h>
#include <elf.h>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <unistd.h>
#include <vector>

// The Loader reads every program's files, so what one holds must not end it, whoever asks for the
// file: a library whose headers, counts or indices lead outside it is refused, and the Loader goes
// on to load the next. See library/loader.md#files-that-cannot-be-read.
namespace desktop {
namespace {

constexpr const char *kPlugin = "/Desktop/Libraries/libtestplugin.so";

// A library's bytes, and where in them its dynamic section says its tables are.
class Library {
public:
  explicit Library(std::string bytes) : bytes_(std::move(bytes)) {}

  const std::string &bytes() const { return bytes_; }
  Elf64_Ehdr &header() { return *at<Elf64_Ehdr>(0); }
  Elf64_Phdr &segment(size_t index) { return at<Elf64_Phdr>(header().e_phoff)[index]; }

  Elf64_Phdr &firstOf(uint32_t type) {
    size_t index = 0;
    while ((index + 1 < header().e_phnum) && (segment(index).p_type != type)) {
      ++index;
    }
    return segment(index);
  }

  Elf64_Dyn &entry(int64_t tag) {
    auto *entry = at<Elf64_Dyn>(firstOf(PT_DYNAMIC).p_offset);
    while ((entry->d_tag != tag) && (entry->d_tag != DT_NULL)) {
      ++entry;
    }
    return *entry;
  }

  // The table a dynamic entry gives the address of.
  template <typename Entry> Entry *table(int64_t tag) {
    auto address = entry(tag).d_un.d_ptr;
    for (size_t index = 0; index < header().e_phnum; ++index) {
      const auto &load = segment(index);
      if ((load.p_type == PT_LOAD) && (address - load.p_vaddr < load.p_filesz)) {
        return at<Entry>(load.p_offset + address - load.p_vaddr);
      }
    }
    return at<Entry>(0);
  }

  void zeroFrom(size_t offset) { std::fill(bytes_.begin() + offset, bytes_.end(), '\0'); }

private:
  template <typename Value> Value *at(size_t offset) {
    return reinterpret_cast<Value *>(bytes_.data() + offset);
  }

  std::string bytes_;
};
} // namespace

int testDamagedImages() {
  constexpr uint32_t kHuge = 0xfffffff0;
  const struct {
    const char *what;
    std::function<void(Library &)> damage;
  } cases[] = {
      {"no words in its hash filter", [](Library &it) { it.table<uint32_t>(DT_GNU_HASH)[2] = 0; }},
      {"a hash filter past its end",
       [](Library &it) { it.table<uint32_t>(DT_GNU_HASH)[2] = kHuge; }},
      {"hash buckets past its end",
       [](Library &it) { it.table<uint32_t>(DT_GNU_HASH)[0] = kHuge; }},
      {"a relocation against no symbol",
       [](Library &it) {
         auto &relocation = *it.table<Elf64_Rela>(DT_JMPREL);
         relocation.r_info = ELF64_R_INFO(uint64_t{kHuge}, ELF64_R_TYPE(relocation.r_info));
       }},
      {"relocations past its end",
       [](Library &it) { it.entry(DT_PLTRELSZ).d_un.d_val = uint64_t{1} << 40; }},
      {"strings past its end",
       [](Library &it) { it.entry(DT_STRSZ).d_un.d_val = uint64_t{1} << 40; }},
      {"a needed name past its strings",
       [](Library &it) { it.entry(DT_NEEDED).d_un.d_val = uint64_t{1} << 40; }},
      {"a segment past its end",
       [](Library &it) {
         auto &load = it.firstOf(PT_LOAD);
         load.p_filesz = load.p_memsz = uint64_t{1} << 40;
       }},
      {"program headers past its end",
       [](Library &it) { it.header().e_phoff = it.bytes().size() - 8; }},
      {"zeroes after its headers", [](Library &it) { it.zeroFrom(0x400); }},
  };

  std::ifstream file(kPlugin, std::ios::binary);
  const std::string plugin((std::istreambuf_iterator<char>(file)),
                           std::istreambuf_iterator<char>());
  if (plugin.size() < sizeof(Elf64_Ehdr)) {
    base::logError("Damaged images: %s could not be read.", kPlugin);
    return 1;
  }

  // Each at a path of its own, which is how an opened object is known.
  int failures = 0;
  auto opens = [&](size_t index, const std::string &bytes) {
    auto path = "/tmp/damaged-" + std::to_string(index) + ".so";
    std::ofstream(path, std::ios::binary) << bytes;
    auto *handle = dlopen(path.c_str(), RTLD_NOW);
    if (handle) {
      dlclose(handle);
    }
    unlink(path.c_str());
    return handle != nullptr;
  };
  for (size_t index = 0; index < std::size(cases); ++index) {
    Library library(plugin);
    cases[index].damage(library);
    if (opens(index, library.bytes())) {
      base::logError("Damaged images: a library with %s was loaded.", cases[index].what);
      ++failures;
    }
  }
  if (!opens(std::size(cases), plugin)) {
    base::logError("Damaged images: the library itself was not loaded: %s.", dlerror());
    ++failures;
  }
  return failures;
}
} // namespace desktop
