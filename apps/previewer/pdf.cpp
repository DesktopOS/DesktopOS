/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   PDF documents for a preview
 *   Desktop Applications
 **********************************************************/
#include <algorithm>
#include <cmath>
#include <fpdf_doc.h>
#include <fpdfview.h>
#include <string>
#include <string_view>
#include <ui/files/preview.h>
#include <vector>

#include "previewer.h"

// A PDF is shown a page at a time, each drawn by PDFium (ports/pdfium) on white. See
// library/ui/files.md#documents.
namespace desktop::ui::files::previewer {
namespace {

// Logical units to a point: a point is a 72nd of an inch and a unit a 96th, as on the web.
constexpr float kUnitsPerPoint = 96.0f / 72.0f;

// Fonts a document names without embedding them are looked for here, the system's fonts, which the
// program starting the helper lets it read.
const char *kFontFolders[] = {kSystemFonts, nullptr};

// PDFium's library, set up once for the process.
void initialize() {
  static bool initialized = [] {
    FPDF_LIBRARY_CONFIG config{};
    config.version = 2;
    config.m_pUserFontPaths = kFontFolders;
    FPDF_InitLibraryWithConfig(&config);
    return true;
  }();
  (void)initialized;
}

// The UTF-8 of the UTF-16 PDFium gives text in, without its terminating NUL.
std::string utf8Of(const std::vector<uint16_t> &utf16) {
  std::string text;
  auto put = [&text](char32_t character) {
    if (character < 0x80) {
      text.push_back(static_cast<char>(character));
    } else if (character < 0x800) {
      text.push_back(static_cast<char>(0xc0 | (character >> 6)));
      text.push_back(static_cast<char>(0x80 | (character & 0x3f)));
    } else if (character < 0x10000) {
      text.push_back(static_cast<char>(0xe0 | (character >> 12)));
      text.push_back(static_cast<char>(0x80 | ((character >> 6) & 0x3f)));
      text.push_back(static_cast<char>(0x80 | (character & 0x3f)));
    } else {
      text.push_back(static_cast<char>(0xf0 | (character >> 18)));
      text.push_back(static_cast<char>(0x80 | ((character >> 12) & 0x3f)));
      text.push_back(static_cast<char>(0x80 | ((character >> 6) & 0x3f)));
      text.push_back(static_cast<char>(0x80 | (character & 0x3f)));
    }
  };
  for (size_t at = 0; at < utf16.size() && utf16[at] != 0; ++at) {
    char32_t unit = utf16[at];
    if (unit >= 0xd800 && unit < 0xdc00 && at + 1 < utf16.size() && utf16[at + 1] >= 0xdc00 &&
        utf16[at + 1] < 0xe000) {
      put(0x10000 + ((unit - 0xd800) << 10) + (utf16[at + 1] - 0xdc00));
      ++at;
    } else if (unit >= 0xd800 && unit < 0xe000) {
      put(0xfffd);
    } else {
      put(unit);
    }
  }
  return text;
}
} // namespace

bool isDocument(const SkData &contents) {
  // The header may follow other bytes, which readers allow in the first kilobyte.
  std::string_view start(static_cast<const char *>(contents.data()),
                         std::min<size_t>(contents.size(), 1024));
  return start.find("%PDF-") != std::string_view::npos;
}

Document::~Document() {
  if (document_) {
    FPDF_CloseDocument(static_cast<FPDF_DOCUMENT>(document_));
  }
}

::PreviewStatus Document::open(sk_sp<SkData> contents, const Asked &asked,
                               ::Preview::OpenResults::Builder answer, Pages &pages) {
  initialize();
  contents_ = std::move(contents);
  asked_ = asked;
  answer.setKind(::PreviewKind::DOCUMENT);
  answer.setFormat("PDF");
  answer.setScalable(true);
  auto *document = FPDF_LoadMemDocument64(contents_->data(), contents_->size(), nullptr);
  if (!document) {
    auto error = FPDF_GetLastError();
    return error == FPDF_ERR_PASSWORD || error == FPDF_ERR_SECURITY ? ::PreviewStatus::LOCKED
                                                                    : ::PreviewStatus::FAILED;
  }
  document_ = document;
  pages_ = std::max(0, FPDF_GetPageCount(document));
  if (pages_ == 0) {
    return ::PreviewStatus::FAILED;
  }
  answer.setPages(static_cast<uint32_t>(pages_));

  // The title its information names, as UTF-16 PDFium measures first.
  auto length = FPDF_GetMetaText(document, "Title", nullptr, 0);
  if (length > 2 && length < 4096) {
    std::vector<uint16_t> title(length / 2);
    FPDF_GetMetaText(document, "Title", title.data(), length);
    auto text = utf8Of(title);
    answer.setTitle(text.substr(0, 200));
  }

  auto first = static_cast<int>(std::min(asked.page, static_cast<uint32_t>(pages_ - 1)));
  answer.setPage(static_cast<uint32_t>(first));
  FS_SIZEF size{};
  if (FPDF_GetPageSizeByIndexF(document, first, &size)) {
    answer.setWidth(static_cast<uint32_t>(std::lround(size.width)));
    answer.setHeight(static_cast<uint32_t>(std::lround(size.height)));
  }
  auto status = draw(first, pages);
  if (status == ::PreviewStatus::DECODED) {
    setPixels(answer.initPixels(), given_);
  }
  return status;
}

::PreviewStatus Document::page(uint32_t index, ::Preview::PageResults::Builder answer,
                               Pages &pages) {
  if (!document_ || index >= static_cast<uint32_t>(pages_)) {
    return ::PreviewStatus::FAILED;
  }
  auto status = draw(static_cast<int>(index), pages);
  if (status == ::PreviewStatus::DECODED) {
    setPixels(answer.initPixels(), given_);
  }
  return status;
}

// Draws page `index` on white, a point to kUnitsPerPoint units at the scale asked for, or smaller
// to fit the size asked for, or as large as fits it when asked to fill it, keeping its proportions.
::PreviewStatus Document::draw(int index, Pages &pages) {
  auto *document = static_cast<FPDF_DOCUMENT>(document_);
  FS_SIZEF size{};
  if (!FPDF_GetPageSizeByIndexF(document, index, &size) || !(size.width > 0) ||
      !(size.height > 0)) {
    return ::PreviewStatus::FAILED;
  }
  auto scale = asked_.drawn(size.width, size.height, kUnitsPerPoint * asked_.scale);
  auto across = std::clamp(static_cast<int>(std::lround(size.width * scale)), 1,
                           static_cast<int>(asked_.width));
  auto down = std::clamp(static_cast<int>(std::lround(size.height * scale)), 1,
                         static_cast<int>(asked_.height));
  given_ = SkImageInfo::MakeN32Premul(across, down);
  if (!pages.make(given_.computeMinByteSize())) {
    return ::PreviewStatus::TOO_LARGE;
  }
  auto *page = FPDF_LoadPage(document, index);
  if (!page) {
    return ::PreviewStatus::FAILED;
  }
  // PDFium's BGRA is the system's N32 byte for byte, and on white every pixel is opaque, so
  // premultiplied or not they are the same.
  auto *bitmap =
      FPDFBitmap_CreateEx(across, down, FPDFBitmap_BGRA, reinterpret_cast<void *>(pages.address),
                          static_cast<int>(given_.minRowBytes()));
  if (!bitmap) {
    FPDF_ClosePage(page);
    return ::PreviewStatus::TOO_LARGE;
  }
  FPDFBitmap_FillRect(bitmap, 0, 0, across, down, 0xffffffff);
  FPDF_RenderPageBitmap(bitmap, page, 0, 0, across, down, 0, FPDF_ANNOT);
  FPDFBitmap_Destroy(bitmap);
  FPDF_ClosePage(page);
  return ::PreviewStatus::DECODED;
}
} // namespace desktop::ui::files::previewer
