/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What Previewer's parts share
 *   Desktop Applications
 **********************************************************/
#pragma once
#include "include/core/SkData.h"
#include "include/core/SkImageInfo.h"
#include "include/core/SkRefCnt.h"
#include <base/pageset.h>
#include <base/vmar.h>
#include <cstdint>
#include <exception>
#include <preview.capnp.h>
#include <unistd.h>

// Previewer shows what one file holds for a preview; see main.cpp and library/ui/files.md#previews.
namespace desktop::ui::files::previewer {

// A file larger than this is not read, and a picture with more pixels than this is not decoded:
// 256 MiB of them at four bytes each.
inline constexpr uint64_t kLargestFile = 128ull << 20;
inline constexpr uint64_t kLargestPixels = 64ull << 20;

// The largest size a program may ask for, across or down.
inline constexpr uint32_t kLargestSide = 16384;

// What open() was asked for: the most pixels across and down, and how many pixels the preview shows
// to a logical unit.
struct Asked {
  uint32_t width = 0, height = 0;
  float scale = 1;
};

// Pages to hold what is given, mapped into this process to be written.
struct Pages {
  base::Pageset pageset;
  base::Vmar reservation;
  uintptr_t address = 0;

  bool make(size_t bytes) {
    auto page = static_cast<size_t>(::sysconf(_SC_PAGESIZE));
    auto size = (bytes + page - 1) / page * page;
    try {
      pageset = base::PagesetRef::create(size);
      pageset.alloc(0, size);
      reservation = base::Vmar::reserve(kCurrentAddressSpace, size);
      address = reservation.map(pageset, size, MemoryPermissions::kReadWrite,
                                MemoryCache::kWriteBack, 0, reservation.start());
    } catch (const std::exception &) {
      return false;
    }
    return true;
  }
};

inline void setPixels(::PreviewPixels::Builder into, const SkImageInfo &given) {
  into.setWidth(static_cast<uint32_t>(given.width()));
  into.setHeight(static_cast<uint32_t>(given.height()));
  into.setRowBytes(static_cast<uint32_t>(given.minRowBytes()));
}

// Whether `contents` begin as a font file the system reads does: TrueType or OpenType, or a
// collection of them.
bool isFont(const SkData &contents);

// Draws a specimen of the font `contents` hold, its first face for a collection, into pages,
// saying what it is in `answer`; see font.cpp.
::PreviewStatus showFont(sk_sp<SkData> contents, const Asked &asked,
                         ::Preview::OpenResults::Builder answer, Pages &pages);
// Whether `contents` hold a PDF document.
bool isDocument(const SkData &contents);

// A PDF document, which PDFium draws a page at a time; see pdf.cpp.
class Document {
public:
  Document() = default;
  ~Document();
  Document(const Document &) = delete;
  Document &operator=(const Document &) = delete;

  // Opens the document `contents` hold and draws its first page into pages, saying what it is in
  // `answer`.
  ::PreviewStatus open(sk_sp<SkData> contents, const Asked &asked,
                       ::Preview::OpenResults::Builder answer, Pages &pages);

  // Draws page `index`, as open() drew the first.
  ::PreviewStatus page(uint32_t index, ::Preview::PageResults::Builder answer, Pages &pages);

private:
  ::PreviewStatus draw(int index, Pages &pages);

  // The file's contents, which PDFium reads from for as long as the document is open.
  sk_sp<SkData> contents_;
  void *document_ = nullptr;
  int pages_ = 0;
  Asked asked_;
  SkImageInfo given_;
};
} // namespace desktop::ui::files::previewer
