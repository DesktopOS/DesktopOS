/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   SVG pictures for a preview
 *   Desktop Applications
 **********************************************************/
#include "include/core/SkCanvas.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkFontMgr.h"
#include "include/core/SkStream.h"
#include "include/core/SkSurface.h"
#include "modules/svg/include/SkSVGDOM.h"
#include "modules/svg/include/SkSVGSVG.h"
#include <algorithm>
#include <cmath>
#include <skia/fonts.h>
#include <string_view>
#include <ui/files/preview.h>

#include "previewer.h"

// An SVG file is drawn by Skia's SVG renderer as a picture at its own size, a CSS pixel to a
// logical unit, at the scale asked for. See library/ui/files.md#svg.
namespace desktop::ui::files::previewer {
namespace {

// The size CSS gives an SVG that says nothing of its own.
constexpr float kDefaultWidth = 300;
constexpr float kDefaultHeight = 150;
} // namespace

bool isSvg(const SkData &contents) {
  // An <svg> element within the first few kilobytes, after an XML declaration, a doctype or
  // comments, as editors write them.
  std::string_view start(static_cast<const char *>(contents.data()),
                         std::min<size_t>(contents.size(), 4096));
  if (start.starts_with("\xef\xbb\xbf")) {
    start.remove_prefix(3);
  }
  auto first = start.find_first_not_of(" \t\r\n");
  if (first == std::string_view::npos || start[first] != '<') {
    return false;
  }
  return start.find("<svg") != std::string_view::npos;
}

::PreviewStatus showSvg(sk_sp<SkData> contents, const Asked &asked,
                        ::Preview::OpenResults::Builder answer, Pages &pages) {
  SkMemoryStream stream(contents);
  // Its text in the system's fonts; it reaches nothing else, since no resource provider is given,
  // so an image or font it links to is left out.
  auto dom = SkSVGDOM::Builder()
                 .setFontManager(desktop::skia::makeFontManager({kSystemFonts}))
                 .make(stream);
  if (!dom) {
    return ::PreviewStatus::UNKNOWN;
  }
  answer.setKind(::PreviewKind::PICTURE);
  answer.setFormat("SVG");
  auto size = dom->containerSize();
  if (size.isEmpty()) {
    // A size given only in percentages: its view box's, or CSS's default.
    const auto &box = dom->getRoot()->getViewBox();
    size = box && !box->isEmpty() ? SkSize::Make(box->width(), box->height())
                                  : SkSize::Make(kDefaultWidth, kDefaultHeight);
    dom->setContainerSize(size);
  }
  if (!std::isfinite(size.width()) || !std::isfinite(size.height())) {
    return ::PreviewStatus::FAILED;
  }
  answer.setWidth(static_cast<uint32_t>(std::lround(std::min(size.width(), 1e6f))));
  answer.setHeight(static_cast<uint32_t>(std::lround(std::min(size.height(), 1e6f))));

  auto scale = std::min({asked.scale, static_cast<float>(asked.width) / size.width(),
                         static_cast<float>(asked.height) / size.height()});
  auto across = std::clamp(static_cast<int>(std::lround(size.width() * scale)), 1,
                           static_cast<int>(asked.width));
  auto down = std::clamp(static_cast<int>(std::lround(size.height() * scale)), 1,
                         static_cast<int>(asked.height));
  auto given = SkImageInfo::MakeN32Premul(across, down, SkColorSpace::MakeSRGB());
  if (static_cast<uint64_t>(across) * static_cast<uint64_t>(down) > kLargestPixels ||
      !pages.make(given.computeMinByteSize())) {
    return ::PreviewStatus::TOO_LARGE;
  }
  auto surface =
      SkSurfaces::WrapPixels(given, reinterpret_cast<void *>(pages.address), given.minRowBytes());
  if (!surface) {
    return ::PreviewStatus::FAILED;
  }
  auto *canvas = surface->getCanvas();
  canvas->clear(SK_ColorTRANSPARENT);
  canvas->scale(static_cast<float>(across) / size.width(),
                static_cast<float>(down) / size.height());
  dom->render(canvas);
  setPixels(answer.initPixels(), given);
  return ::PreviewStatus::DECODED;
}
} // namespace desktop::ui::files::previewer
