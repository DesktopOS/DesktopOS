#pragma once
#include "include/core/SkImage.h"
#include "include/core/SkPixmap.h"
#include "include/core/SkSurface.h"
#include <cstdint>

namespace desktop::drawing {
// Borrowed BGRA storage. Dimensions are pixels; stride is bytes. Opaque unless `premultiplied`,
// when the top byte is alpha and the color is premultiplied by it.
struct Raster {
  uint32_t *pixels = nullptr;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t stride = 0;
  bool premultiplied = false;

  SkAlphaType alphaType() const {
    return premultiplied ? kPremul_SkAlphaType : kOpaque_SkAlphaType;
  }
};

// The surface must be destroyed before its writable storage is reused or unmapped.
inline sk_sp<SkSurface> wrapRaster(const Raster &target) {
  return SkSurfaces::WrapPixels(
      SkImageInfo::Make(target.width, target.height, kBGRA_8888_SkColorType, target.alphaType()),
      target.pixels, target.stride);
}

// An image of the storage, read in place on every draw, so writes to it show in the next draw. The
// storage must outlive every draw of the image.
inline sk_sp<SkImage> borrowRaster(const Raster &source) {
  const SkPixmap pixels(
      SkImageInfo::Make(source.width, source.height, kBGRA_8888_SkColorType, source.alphaType()),
      source.pixels, source.stride);
  return SkImages::RasterFromPixmap(pixels, nullptr, nullptr);
}
} // namespace desktop::drawing
