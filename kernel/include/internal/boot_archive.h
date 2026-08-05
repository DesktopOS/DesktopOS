/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Boot archive (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <boost/core/noncopyable.hpp>
#include <cstddef>
#include <cstdint>
#include <desktop/types.h>
#include <internal/pageset.h>

namespace desktop::kernel {

// The archive itself, kept as a pageset so that user space can read what the kernel booted from.
// Machine-specific startup fills this in once it knows where the boot loader put the blob, instead
// of returning those pages to the free list, and nothing releases it: the memory is the archive,
// and there is no second copy to hand out later.
//
// Null on a machine whose startup has not been taught to do that yet.
extern PagesetRef BootArchivePageset;

// The boot archive is the single blob of named files a boot loader hands to the kernel: the
// driver database and every driver needed before a file system is available. The layout is
// fixed and little-endian so that one parser serves every machine, and only the delivery of
// the blob is machine-specific.
//
// tools/mkbootarchive.py writes it, and is the authoritative description of the format.
class BootArchive : private boost::noncopyable {
public:
  static constexpr char kMagic[8] = {'D', 'T', 'O', 'P', 'A', 'R', 'C', 'H'};
  static constexpr uint32_t kVersion = 1;
  static constexpr size_t kNameSize = 64;

  struct Header {
    char magic[8];
    uint32_t version;

    // Sizes of the two structures as the writer knows them. Both are lower bounds: a later
    // version may append fields, so a reader must step by these rather than by sizeof.
    uint32_t headerSize;
    uint32_t entrySize;

    uint32_t entryCount;

    // Power of two that every payload offset is a multiple of, so that images can be mapped
    // rather than copied when it matches the page size.
    uint32_t payloadAlignment;

    uint32_t reserved;
    uint64_t archiveSize;
  } Packed(8);

  struct Entry {
    // NUL-terminated, so at most kNameSize - 1 characters.
    char name[kNameSize];

    // From the start of the archive. Payload padding is zeroed, and every payload is followed
    // by at least one zero byte, so a text entry can be used as a C string in place.
    uint64_t offset;
    uint64_t size;
  } Packed(8);

  static_assert(sizeof(Header) == 40);
  static_assert(sizeof(Entry) == 80);

  struct File {
    const char *name;
    const void *data;
    size_t size;
  };

  class Iterator {
  public:
    Iterator(const BootArchive *archive, uint32_t index) : archive_(archive), index_(index) {}

    File operator*() const { return archive_->file(index_); }
    Iterator &operator++() {
      ++index_;
      return *this;
    }
    bool operator!=(const Iterator &other) const { return index_ != other.index_; }

  private:
    const BootArchive *archive_;
    uint32_t index_;
  };

  // Validates the archive and panics if it is malformed. size is the extent the boot loader
  // reported, which may be larger than the archive's own recorded size.
  BootArchive(const void *base, size_t size);

  Iterator begin() const { return Iterator(this, 0); }
  Iterator end() const { return Iterator(this, count_); }
  uint32_t count() const { return count_; }
  File file(uint32_t index) const;

private:
  const Entry *entry(uint32_t index) const;

  const void *base_;
  uint32_t count_;
  const void *entries_;
  uint32_t entrySize_;
};
} // namespace desktop::kernel
