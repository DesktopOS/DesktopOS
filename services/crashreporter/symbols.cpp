/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Symbol tables
 *   Desktop Crash Reporter
 **********************************************************/
#include "symbols.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <cxxabi.h>

namespace desktop::crashreporter {
namespace {

// The 64-bit little-endian ELF structures this reads, declared here rather than taken from <elf.h>
// so the same code builds on the build machine, which has none.
struct FileHeader {
  uint8_t ident[16];
  uint16_t type;
  uint16_t machine;
  uint32_t version;
  uint64_t entry;
  uint64_t programHeaders;
  uint64_t sectionHeaders;
  uint32_t flags;
  uint16_t headerSize;
  uint16_t programHeaderSize;
  uint16_t programHeaderCount;
  uint16_t sectionHeaderSize;
  uint16_t sectionHeaderCount;
  uint16_t sectionNames;
};

struct ProgramHeader {
  uint32_t type;
  uint32_t flags;
  uint64_t offset;
  uint64_t address;
  uint64_t physicalAddress;
  uint64_t fileSize;
  uint64_t memorySize;
  uint64_t align;
};

struct SectionHeader {
  uint32_t name;
  uint32_t type;
  uint64_t flags;
  uint64_t address;
  uint64_t offset;
  uint64_t size;
  uint32_t link;
  uint32_t info;
  uint64_t align;
  uint64_t entrySize;
};

struct Symbol {
  uint32_t name;
  uint8_t info;
  uint8_t other;
  uint16_t section;
  uint64_t value;
  uint64_t size;
};

struct NoteHeader {
  uint32_t nameSize;
  uint32_t descriptionSize;
  uint32_t type;
};

static_assert(sizeof(FileHeader) == 64);
static_assert(sizeof(ProgramHeader) == 56);
static_assert(sizeof(SectionHeader) == 64);
static_assert(sizeof(Symbol) == 24);

constexpr uint32_t kProgramNote = 4;
constexpr uint32_t kSectionSymbols = 2;
constexpr uint32_t kSectionNote = 7;
constexpr uint32_t kSectionDynamicSymbols = 11;
constexpr uint8_t kSymbolFunction = 2;
constexpr uint8_t kSymbolIndirectFunction = 10;
constexpr uint32_t kNoteBuildId = 3;

// Bounds what a damaged or hostile header can make this read.
constexpr uint64_t kMaxTableBytes = 256ull * 1024 * 1024;
constexpr uint32_t kMaxHeaders = 4096;
constexpr uint64_t kMaxNotesBytes = 64 * 1024;

bool readHeader(const ByteReader &read, FileHeader &header) {
  return read(0, &header, sizeof(header)) &&
         !memcmp(header.ident,
                 "\x7f"
                 "ELF",
                 4) &&
         (header.ident[4] == 2) && (header.ident[5] == 1);
}

// The build ID among the notes in `notes`, or empty.
std::vector<uint8_t> buildIdIn(const std::vector<uint8_t> &notes) {
  size_t at = 0;
  while (at + sizeof(NoteHeader) <= notes.size()) {
    NoteHeader note;
    memcpy(&note, notes.data() + at, sizeof(note));
    at += sizeof(note);

    auto nameSize = (static_cast<size_t>(note.nameSize) + 3) & ~size_t{3};
    auto descriptionSize = (static_cast<size_t>(note.descriptionSize) + 3) & ~size_t{3};
    if ((nameSize > notes.size() - at) || (descriptionSize > notes.size() - at - nameSize)) {
      break;
    }

    if ((note.type == kNoteBuildId) && (note.nameSize == 4) &&
        !memcmp(notes.data() + at, "GNU", 4)) {
      auto description = notes.begin() + static_cast<ptrdiff_t>(at + nameSize);
      return std::vector<uint8_t>(description, description + note.descriptionSize);
    }
    at += nameSize + descriptionSize;
  }
  return {};
}

std::vector<uint8_t> readBytes(const ByteReader &read, uint64_t offset, uint64_t size) {
  std::vector<uint8_t> bytes(static_cast<size_t>(size));
  if (!size || !read(offset, bytes.data(), bytes.size())) {
    bytes.clear();
  }
  return bytes;
}
} // namespace

std::vector<uint8_t> buildIdOf(const ByteReader &read) {
  FileHeader header;
  if (!readHeader(read, header) || (header.programHeaderSize != sizeof(ProgramHeader)) ||
      (header.programHeaderCount > kMaxHeaders)) {
    return {};
  }

  // A note segment is at the same offset in the file as in memory for the images the tree links:
  // the headers and notes are in the first loaded segment, which starts at the file's start.
  for (uint16_t index = 0; index < header.programHeaderCount; ++index) {
    ProgramHeader segment;
    if (!read(header.programHeaders + index * sizeof(segment), &segment, sizeof(segment))) {
      return {};
    }
    if ((segment.type != kProgramNote) || (segment.fileSize > kMaxNotesBytes)) {
      continue;
    }
    if (auto found = buildIdIn(readBytes(read, segment.offset, segment.fileSize)); !found.empty()) {
      return found;
    }
  }
  return {};
}

SymbolTable SymbolTable::read(const ByteReader &read) {
  SymbolTable table;
  FileHeader header;
  if (!readHeader(read, header) || (header.sectionHeaderSize != sizeof(SectionHeader)) ||
      (header.sectionHeaderCount > kMaxHeaders)) {
    return table;
  }

  std::vector<SectionHeader> sections(header.sectionHeaderCount);
  if (sections.empty() ||
      !read(header.sectionHeaders, sections.data(), sections.size() * sizeof(SectionHeader))) {
    return table;
  }

  const SectionHeader *symbols = nullptr;
  for (const auto &section : sections) {
    if ((section.type == kSectionSymbols) ||
        ((section.type == kSectionDynamicSymbols) && !symbols)) {
      symbols = &section;
    }
    if ((section.type == kSectionNote) && table.buildId_.empty() &&
        (section.size <= kMaxNotesBytes)) {
      table.buildId_ = buildIdIn(readBytes(read, section.offset, section.size));
    }
  }
  if (!symbols || (symbols->link >= sections.size()) || (symbols->size > kMaxTableBytes) ||
      (sections[symbols->link].size > kMaxTableBytes)) {
    return table;
  }
  table.complete_ = symbols->type == kSectionSymbols;

  const auto &strings = sections[symbols->link];
  table.names_.resize(static_cast<size_t>(strings.size) + 1);
  if (!read(strings.offset, table.names_.data(), static_cast<size_t>(strings.size))) {
    return {};
  }
  table.names_.back() = 0;

  std::vector<Symbol> entries(static_cast<size_t>(symbols->size / sizeof(Symbol)));
  if (entries.empty() || !read(symbols->offset, entries.data(), entries.size() * sizeof(Symbol))) {
    return {};
  }

  for (const auto &entry : entries) {
    auto type = entry.info & 0xf;
    if (((type != kSymbolFunction) && (type != kSymbolIndirectFunction)) || !entry.section ||
        !entry.value || (entry.name >= strings.size)) {
      continue;
    }
    table.functions_.push_back({entry.value, entry.size, entry.name});
  }

  // By start, and of functions starting at one address (aliases, and a local beside a global of the
  // same code), the one with a size first.
  std::sort(table.functions_.begin(), table.functions_.end(),
            [](const Function &left, const Function &right) {
              return (left.start != right.start) ? (left.start < right.start)
                                                 : (left.size > right.size);
            });
  return table;
}

std::optional<SymbolTable::Found> SymbolTable::find(uint64_t offset) const {
  auto after = std::upper_bound(
      functions_.begin(), functions_.end(), offset,
      [](uint64_t value, const Function &function) { return value < function.start; });
  if (after == functions_.begin()) {
    return std::nullopt;
  }
  auto holding = std::prev(after);

  // Back to the first entry at that address, which has the size if any does.
  while ((holding != functions_.begin()) && (std::prev(holding)->start == holding->start)) {
    --holding;
  }

  auto into = offset - holding->start;
  if (holding->size ? (into >= holding->size)
                    : ((after != functions_.end()) && (offset >= after->start))) {
    return std::nullopt;
  }
  return Found{std::string(names_.data() + holding->name), into};
}

std::string demangle(const std::string &name) {
  // ThinLTO renames a local function it moves between modules with a suffix of the module's hash,
  // which says nothing to a person reading a backtrace.
  auto plain = name.substr(0, name.find(".llvm."));

  int status = 0;
  char *readable = abi::__cxa_demangle(plain.c_str(), nullptr, nullptr, &status);
  if (!readable || status) {
    free(readable);
    return plain;
  }
  std::string result(readable);
  free(readable);
  return result;
}

std::shared_ptr<const SymbolTable> SymbolCache::find(const std::string &path,
                                                     const std::vector<uint8_t> &buildId,
                                                     const Opener &opener) {
  auto matches = [&buildId](const SymbolTable &table) {
    return buildId.empty() || (table.buildId() == buildId);
  };

  for (auto entry = entries_.begin(); entry != entries_.end(); ++entry) {
    if (entry->path != path) {
      continue;
    }
    if (matches(*entry->table)) {
      entries_.splice(entries_.begin(), entries_, entry);
      return entries_.front().table;
    }
    entries_.erase(entry);
    break;
  }

  auto reader = opener(path);
  if (!reader) {
    return nullptr;
  }
  auto table = std::make_shared<const SymbolTable>(SymbolTable::read(*reader));
  if (!matches(*table)) {
    return nullptr;
  }

  entries_.push_front({path, table});
  if (entries_.size() > capacity_) {
    entries_.pop_back();
  }
  return table;
}
} // namespace desktop::crashreporter
