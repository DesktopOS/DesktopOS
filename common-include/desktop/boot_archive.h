/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Boot archive
 *   Desktop Shared Component
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace desktop {

// Why a blob could not be read as a boot archive. The reader itself has no failure policy: the
// kernel cannot recover from a bad archive, while a user process can report one and end normally.
enum class BootArchiveStatus {
  kSuccess,
  kTruncated,
  kInvalidMagic,
  kUnsupportedVersion,
  kInvalidHeader,
  kInvalidEntry,
};

const char *bootArchiveStatusMessage(BootArchiveStatus status);

// A validated view of the single blob the boot loader handed to the system. It owns no memory and
// allocates none: files continue to name the archive in place, which is what lets an ELF segment be
// mapped directly out of the pageset that holds it.
class BootArchive {
public:
  struct File {
    // `path` is the complete entry name. `name` is the component after its last slash, or the whole
    // entry for the version-one flat archive.
    std::string_view path;
    std::string_view name;
    const void *data = nullptr;
    size_t offset = 0;
    size_t size = 0;
  };

  class Iterator {
  public:
    File operator*() const;
    Iterator &operator++();
    bool operator==(const Iterator &other) const;

  private:
    friend class BootArchive;
    Iterator(const BootArchive *archive, uint32_t index) : archive_(archive), index_(index) {}

    const BootArchive *archive_;
    uint32_t index_;
  };

  class DirectoryIterator {
  public:
    DirectoryIterator(const BootArchive *archive, std::string_view directory, uint32_t index);
    File operator*() const;
    DirectoryIterator &operator++();
    bool operator==(const DirectoryIterator &other) const;

  private:
    void seek();

    const BootArchive *archive_;
    std::string_view directory_;
    uint32_t index_;
  };

  class DirectoryRange {
  public:
    DirectoryIterator begin() const;
    DirectoryIterator end() const;

  private:
    friend class BootArchive;
    DirectoryRange(const BootArchive *archive, std::string_view directory)
        : archive_(archive), directory_(directory) {}

    const BootArchive *archive_;
    std::string_view directory_;
  };

  BootArchive() = default;
  BootArchive(const void *base, size_t size);

  bool valid() const { return status_ == BootArchiveStatus::kSuccess; }
  explicit operator bool() const { return valid(); }
  BootArchiveStatus status() const { return status_; }

  Iterator begin() const { return Iterator(this, 0); }
  Iterator end() const { return Iterator(this, count_); }
  uint32_t count() const { return count_; }

  // An exact entry name. The final version of the format makes this an absolute path; version one
  // calls the same field a name, which keeps this useful while its two readers are consolidated.
  bool find(std::string_view path, File &file) const;

  // A file named by one component directly inside `directory`, without constructing a path.
  bool findIn(std::string_view directory, std::string_view name, File &file) const;

  // Files immediately in `directory`. Descendants of a child directory are not included.
  DirectoryRange filesIn(std::string_view directory) const {
    return DirectoryRange(this, directory);
  }

private:
  File file(uint32_t index) const;
  const void *entry(uint32_t index) const;
  bool isDirectChild(std::string_view path, std::string_view directory) const;

  const uint8_t *base_ = nullptr;
  const uint8_t *entries_ = nullptr;
  uint32_t count_ = 0;
  uint32_t entrySize_ = 0;
  BootArchiveStatus status_ = BootArchiveStatus::kTruncated;
};
} // namespace desktop
