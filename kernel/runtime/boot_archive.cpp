/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Boot archive reader
 *   Desktop Kernel Core Component
 **********************************************************/
#include <cstring>
#include <desktop/kernel.h>
#include <internal/boot_archive.h>
#include <private/runtime.h>

namespace desktop::kernel {

PagesetRef BootArchivePageset;

BootArchive::BootArchive(const void *base, size_t size) : base_(base) {
  if (size < sizeof(Header)) {
    panic("The boot archive is truncated");
  }

  auto header = reinterpret_cast<const Header *>(base);
  if (memcmp(header->magic, kMagic, sizeof(header->magic))) {
    panic("The boot archive is corrupt");
  }

  if (header->version != kVersion) {
    panic("The boot archive version is not supported");
  }

  if ((header->headerSize < sizeof(Header)) || (header->entrySize < sizeof(Entry))) {
    panic("The boot archive is corrupt");
  }

  if ((header->archiveSize > size) || (header->archiveSize < header->headerSize)) {
    panic("The boot archive is truncated");
  }

  if (!isPowerOf2(header->payloadAlignment)) {
    panic("The boot archive is corrupt");
  }

  // The entry table follows the header, and all of it must fall inside the archive.
  if (header->entryCount > (header->archiveSize - header->headerSize) / header->entrySize) {
    panic("The boot archive is corrupt");
  }

  count_ = header->entryCount;
  entries_ = addPtr(base, static_cast<size_t>(header->headerSize));
  entrySize_ = header->entrySize;

  for (uint32_t i = 0; i < count_; ++i) {
    auto e = entry(i);

    if (!memchr(e->name, '\0', sizeof(e->name))) {
      panic("The boot archive is corrupt");
    }

    if ((e->offset % header->payloadAlignment) || (e->offset > header->archiveSize) ||
        (e->size > header->archiveSize - e->offset)) {
      panic("The boot archive is corrupt");
    }
  }
}

BootArchive::File BootArchive::file(uint32_t index) const {
  auto e = entry(index);
  return {e->name, addPtr(base_, static_cast<size_t>(e->offset)), static_cast<size_t>(e->size)};
}

const BootArchive::Entry *BootArchive::entry(uint32_t index) const {
  assert(index < count_);
  return reinterpret_cast<const Entry *>(addPtr(entries_, static_cast<size_t>(index) * entrySize_));
}
} // namespace desktop::kernel
