/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Boot archive reader
 *   Desktop Shared Component
 **********************************************************/
#include <desktop/boot_archive.h>

#include <cstring>

namespace desktop {
namespace {
constexpr char kMagic[8] = {'D', 'T', 'O', 'P', 'A', 'R', 'C', 'H'};
constexpr uint32_t kVersion = 2;
constexpr size_t kNameSize = 64;

struct Header {
  char magic[8];
  uint32_t version;
  uint32_t headerSize;
  uint32_t entrySize;
  uint32_t entryCount;
  uint32_t payloadAlignment;
  uint32_t reserved;
  uint64_t archiveSize;
} __attribute__((packed, aligned(8)));

struct Entry {
  char path[kNameSize];
  uint64_t offset;
  uint64_t size;
} __attribute__((packed, aligned(8)));

static_assert(sizeof(Header) == 40);
static_assert(sizeof(Entry) == 80);

bool isPowerOfTwo(uint32_t value) { return value && !(value & (value - 1)); }

std::string_view entryPath(const Entry &entry) {
  auto end = static_cast<const char *>(memchr(entry.path, '\0', sizeof(entry.path)));
  return std::string_view(entry.path,
                          end ? static_cast<size_t>(end - entry.path) : sizeof(entry.path));
}

bool overlaps(const Entry &left, const Entry &right) {
  // Empty files occupy their required trailing zero byte for overlap purposes.
  auto leftSize = left.size + 1;
  auto rightSize = right.size + 1;
  return (left.offset < right.offset + rightSize) && (right.offset < left.offset + leftSize);
}

bool isCanonicalPath(std::string_view path) {
  if ((path.size() < 2) || (path.front() != '/') || (path.back() == '/')) {
    return false;
  }

  size_t component = 1;
  while (component < path.size()) {
    auto slash = path.find('/', component);
    auto end = slash == std::string_view::npos ? path.size() : slash;
    auto name = path.substr(component, end - component);

    if (name.empty() || (name == ".") || (name == "..")) {
      return false;
    }

    for (auto character : name) {
      if (static_cast<unsigned char>(character) > 0x7f) {
        return false;
      }
    }

    component = end + 1;
  }

  return true;
}
} // namespace

const char *bootArchiveStatusMessage(BootArchiveStatus status) {
  switch (status) {
  case BootArchiveStatus::kSuccess:
    return "the boot archive is valid";
  case BootArchiveStatus::kTruncated:
    return "the boot archive is truncated";
  case BootArchiveStatus::kInvalidMagic:
    return "the boot archive has the wrong magic";
  case BootArchiveStatus::kUnsupportedVersion:
    return "the boot archive version is not supported";
  case BootArchiveStatus::kInvalidHeader:
    return "the boot archive header is corrupt";
  case BootArchiveStatus::kInvalidEntry:
    return "the boot archive entry table is corrupt";
  case BootArchiveStatus::kInvalidPath:
    return "the boot archive contains a noncanonical path";
  }

  return "the boot archive is corrupt";
}

uint64_t BootArchive::length(const void *base, size_t available) {
  auto header = static_cast<const Header *>(base);
  if ((available < sizeof(Header)) || memcmp(header->magic, kMagic, sizeof(header->magic)) ||
      (header->version != kVersion)) {
    return 0;
  }
  return header->archiveSize;
}

BootArchive::BootArchive(const void *archive, size_t size)
    : base_(static_cast<const uint8_t *>(archive)) {
  if (!base_ || (size < sizeof(Header))) {
    return;
  }

  auto header = reinterpret_cast<const Header *>(base_);
  if (memcmp(header->magic, kMagic, sizeof(header->magic)) != 0) {
    status_ = BootArchiveStatus::kInvalidMagic;
    return;
  }

  if (header->version != kVersion) {
    status_ = BootArchiveStatus::kUnsupportedVersion;
    return;
  }

  if ((header->headerSize < sizeof(Header)) || (header->entrySize < sizeof(Entry)) ||
      !isPowerOfTwo(header->payloadAlignment) || header->reserved || (header->archiveSize > size) ||
      (header->archiveSize < header->headerSize)) {
    status_ = header->archiveSize > size ? BootArchiveStatus::kTruncated
                                         : BootArchiveStatus::kInvalidHeader;
    return;
  }

  if (header->entryCount > (header->archiveSize - header->headerSize) / header->entrySize) {
    status_ = BootArchiveStatus::kInvalidHeader;
    return;
  }

  auto tableEnd = static_cast<uint64_t>(header->headerSize) +
                  static_cast<uint64_t>(header->entryCount) * header->entrySize;
  auto alignment = static_cast<uint64_t>(header->payloadAlignment);
  if (tableEnd > UINT64_MAX - (alignment - 1)) {
    status_ = BootArchiveStatus::kInvalidHeader;
    return;
  }
  auto payloadStart = (tableEnd + alignment - 1) & ~(alignment - 1);

  entries_ = base_ + header->headerSize;
  count_ = header->entryCount;
  entrySize_ = header->entrySize;

  for (uint32_t i = 0; i < count_; ++i) {
    auto each = static_cast<const Entry *>(entry(i));
    if (!memchr(each->path, '\0', sizeof(each->path)) ||
        (each->offset % header->payloadAlignment) || (each->offset < payloadStart) ||
        (each->offset >= header->archiveSize) ||
        (each->size >= header->archiveSize - each->offset) || base_[each->offset + each->size]) {
      status_ = BootArchiveStatus::kInvalidEntry;
      count_ = 0;
      return;
    }

    if (!isCanonicalPath(entryPath(*each))) {
      status_ = BootArchiveStatus::kInvalidPath;
      count_ = 0;
      return;
    }

    for (uint32_t j = 0; j < i; ++j) {
      auto prior = static_cast<const Entry *>(entry(j));
      if ((entryPath(*each) == entryPath(*prior)) || overlaps(*each, *prior)) {
        status_ = BootArchiveStatus::kInvalidEntry;
        count_ = 0;
        return;
      }
    }
  }

  status_ = BootArchiveStatus::kSuccess;
}

BootArchive::File BootArchive::file(uint32_t index) const {
  auto item = static_cast<const Entry *>(entry(index));
  auto path = entryPath(*item);
  auto slash = path.rfind('/');
  auto name = slash == std::string_view::npos ? path : path.substr(slash + 1);
  return {path, name, base_ + item->offset, static_cast<size_t>(item->offset),
          static_cast<size_t>(item->size)};
}

const void *BootArchive::entry(uint32_t index) const {
  return entries_ + static_cast<size_t>(index) * entrySize_;
}

bool BootArchive::find(std::string_view path, File &result) const {
  if (!valid()) {
    return false;
  }

  for (auto file : *this) {
    if (file.path == path) {
      result = file;
      return true;
    }
  }

  return false;
}

bool BootArchive::isDirectChild(std::string_view path, std::string_view directory) const {
  if (directory == "/") {
    return (path.size() > 1) && (path[0] == '/') && (path.find('/', 1) == std::string_view::npos);
  }

  if (directory.empty() || (path.size() <= directory.size() + 1) || !path.starts_with(directory) ||
      (path[directory.size()] != '/')) {
    return false;
  }

  return path.find('/', directory.size() + 1) == std::string_view::npos;
}

bool BootArchive::findIn(std::string_view directory, std::string_view name, File &result) const {
  if (name.empty() || (name.find('/') != std::string_view::npos)) {
    return false;
  }

  for (auto file : filesIn(directory)) {
    if (file.name == name) {
      result = file;
      return true;
    }
  }

  return false;
}

BootArchive::File BootArchive::Iterator::operator*() const { return archive_->file(index_); }

BootArchive::Iterator &BootArchive::Iterator::operator++() {
  ++index_;
  return *this;
}

bool BootArchive::Iterator::operator==(const Iterator &other) const {
  return (archive_ == other.archive_) && (index_ == other.index_);
}

BootArchive::DirectoryIterator::DirectoryIterator(const BootArchive *archive,
                                                  std::string_view directory, uint32_t index)
    : archive_(archive), directory_(directory), index_(index) {
  seek();
}

void BootArchive::DirectoryIterator::seek() {
  while ((index_ < archive_->count_) &&
         !archive_->isDirectChild(archive_->file(index_).path, directory_)) {
    ++index_;
  }
}

BootArchive::File BootArchive::DirectoryIterator::operator*() const {
  return archive_->file(index_);
}

BootArchive::DirectoryIterator &BootArchive::DirectoryIterator::operator++() {
  ++index_;
  seek();
  return *this;
}

bool BootArchive::DirectoryIterator::operator==(const DirectoryIterator &other) const {
  return (archive_ == other.archive_) && (directory_ == other.directory_) &&
         (index_ == other.index_);
}

BootArchive::DirectoryIterator BootArchive::DirectoryRange::begin() const {
  return DirectoryIterator(archive_, directory_, 0);
}

BootArchive::DirectoryIterator BootArchive::DirectoryRange::end() const {
  return DirectoryIterator(archive_, directory_, archive_->count_);
}
} // namespace desktop
