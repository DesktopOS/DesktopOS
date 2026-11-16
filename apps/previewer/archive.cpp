/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Archives for a preview: what they hold
 *   Desktop Applications
 **********************************************************/
#include <archive.h>
#include <archive_entry.h>
#include <cstring>
#include <string>
#include <ui/files/preview.h>

#include "previewer.h"

// An archive is shown as the list of what it holds, read by libarchive (ports/libarchive) from its
// entries' headers, without extracting anything. See library/ui/files.md#archives.
namespace desktop::ui::files::previewer {
namespace {

// The name a person knows an archive's format by.
const char *formatName(int format) {
  switch (format & ARCHIVE_FORMAT_BASE_MASK) {
  case ARCHIVE_FORMAT_ZIP:
    return "ZIP archive";
  case ARCHIVE_FORMAT_TAR:
    return "tar archive";
  case ARCHIVE_FORMAT_7ZIP:
    return "7-Zip archive";
  case ARCHIVE_FORMAT_ISO9660:
    return "ISO image";
  case ARCHIVE_FORMAT_RAR:
  case ARCHIVE_FORMAT_RAR_V5:
    return "RAR archive";
  case ARCHIVE_FORMAT_CPIO:
    return "cpio archive";
  case ARCHIVE_FORMAT_XAR:
    return "XAR archive";
  case ARCHIVE_FORMAT_CAB:
    return "CAB archive";
  case ARCHIVE_FORMAT_LHA:
    return "LHA archive";
  case ARCHIVE_FORMAT_AR:
    return "ar archive";
  case ARCHIVE_FORMAT_WARC:
    return "WARC archive";
  default:
    return nullptr;
  }
}

// The compression a whole archive is wrapped in, as a person names it, or none.
const char *filterName(int filter) {
  switch (filter) {
  case ARCHIVE_FILTER_GZIP:
    return "gzip";
  case ARCHIVE_FILTER_BZIP2:
    return "bzip2";
  case ARCHIVE_FILTER_XZ:
    return "xz";
  case ARCHIVE_FILTER_LZMA:
    return "LZMA";
  case ARCHIVE_FILTER_LZIP:
    return "lzip";
  case ARCHIVE_FILTER_ZSTD:
    return "Zstandard";
  case ARCHIVE_FILTER_COMPRESS:
    return "compress";
  default:
    return nullptr;
  }
}

struct Reading {
  explicit Reading(const SkData &contents) : archive(archive_read_new()) {
    archive_read_support_filter_all(archive);
    archive_read_support_format_all(archive);
    open = archive_read_open_memory(archive, contents.data(), contents.size()) == ARCHIVE_OK;
  }
  ~Reading() { archive_read_free(archive); }
  Reading(const Reading &) = delete;
  Reading &operator=(const Reading &) = delete;
  struct archive *archive;
  bool open = false;
};
} // namespace

::PreviewStatus showArchive(const SkData &contents, ::Preview::OpenResults::Builder answer,
                            Pages &pages) {
  Reading reading(contents);
  if (!reading.open) {
    return ::PreviewStatus::UNKNOWN;
  }
  // The first header says whether this is an archive at all.
  struct archive_entry *entry = nullptr;
  auto status = archive_read_next_header(reading.archive, &entry);
  const auto *name = formatName(archive_format(reading.archive));
  if ((status != ARCHIVE_OK && status != ARCHIVE_WARN && status != ARCHIVE_EOF) || !name) {
    return ::PreviewStatus::UNKNOWN;
  }
  std::string format = name;
  if (const auto *filter = filterName(archive_filter_code(reading.archive, 0))) {
    format += std::string(", ") + filter;
  }
  answer.setKind(::PreviewKind::LISTING);
  answer.setFormat(format);

  // A line for each entry: its type, its size, when it was last modified, and its path, separated
  // by tabs, which are taken out of the path, with any other control character.
  std::string listing;
  uint32_t entries = 0;
  auto partial = false;
  while (status == ARCHIVE_OK || status == ARCHIVE_WARN) {
    if (entries == kLargestListing || listing.size() > kLargestPreviewText - 4096) {
      partial = true;
      break;
    }
    const char *path = archive_entry_pathname_utf8(entry);
    if (!path) {
      path = archive_entry_pathname(entry);
    }
    std::string cleaned(path ? path : "");
    for (auto &character : cleaned) {
      if (static_cast<unsigned char>(character) < 0x20 || character == 0x7f) {
        character = '?';
      }
    }
    auto type = archive_entry_filetype(entry);
    char kind = type == AE_IFDIR ? 'd' : type == AE_IFLNK ? 'l' : 'f';
    listing += kind;
    listing += '\t';
    listing += archive_entry_size_is_set(entry) ? std::to_string(archive_entry_size(entry)) : "";
    listing += '\t';
    listing += archive_entry_mtime_is_set(entry) ? std::to_string(archive_entry_mtime(entry)) : "";
    listing += '\t';
    listing += cleaned;
    listing += '\n';
    ++entries;
    status = archive_read_next_header(reading.archive, &entry);
  }
  if (status != ARCHIVE_EOF && !partial && entries == 0) {
    return ::PreviewStatus::FAILED;
  }
  // A damaged archive lists what came before the damage, as a picture shows what decoded of it.
  partial = partial || (status != ARCHIVE_EOF && status != ARCHIVE_OK && status != ARCHIVE_WARN);
  if (!listing.empty()) {
    if (!pages.make(listing.size())) {
      return ::PreviewStatus::TOO_LARGE;
    }
    std::memcpy(reinterpret_cast<void *>(pages.address), listing.data(), listing.size());
  }
  answer.setText(static_cast<uint32_t>(listing.size()));
  answer.setPartial(partial);
  answer.setEntries(entries);
  return ::PreviewStatus::DECODED;
}
} // namespace desktop::ui::files::previewer
