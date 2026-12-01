#pragma once
#include "include/core/SkColorSpace.h"
#include "include/core/SkImage.h"
#include "include/core/SkPixmap.h"
#include "include/core/SkSurface.h"
#include <cstdint>
#include <display/color.h>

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

// The space with `primaries` and sRGB's curve, as a window's output composes in
// (window::Configuration::colorPrimaries): sRGB itself for sRGB's, and null for primaries that make
// no space.
inline sk_sp<SkColorSpace> spaceOf(const display::color::Primaries &primaries) {
  if (primaries == display::color::kSrgb) {
    return SkColorSpace::MakeSRGB();
  }
  auto matrix = display::color::toXyzD50(primaries);
  if (!matrix) {
    return nullptr;
  }
  skcms_Matrix3x3 gamut;
  for (size_t row = 0; row < 3; ++row) {
    for (size_t column = 0; column < 3; ++column) {
      gamut.vals[row][column] = static_cast<float>(matrix->rows[row][column]);
    }
  }
  return SkColorSpace::MakeRGB(SkNamedTransferFn::kSRGB, gamut);
}

// The surface must be destroyed before its writable storage is reused or unmapped. Drawn in
// `space`, it converts images and colors of other spaces into it; with none, it takes what it is
// given as it is.
inline sk_sp<SkSurface> wrapRaster(const Raster &target, sk_sp<SkColorSpace> space = nullptr) {
  return SkSurfaces::WrapPixels(SkImageInfo::Make(target.width, target.height,
                                                  kBGRA_8888_SkColorType, target.alphaType(),
                                                  std::move(space)),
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

// `image` taken as being in `space`, reading the same pixels, so writes to an image borrowRaster
// made show in the next draw of either. SkImage::reinterpretColorSpace copies a raster image's
// pixels, and the copy would go on showing them as they were; a texture's it shares, so it serves
// for those. The new image holds `image`; its storage must outlive every draw of both.
inline sk_sp<SkImage> reinterpretInPlace(const sk_sp<SkImage> &image, sk_sp<SkColorSpace> space) {
  SkPixmap pixels;
  if (image->isTextureBacked() || !image->peekPixels(&pixels)) {
    return image->reinterpretColorSpace(std::move(space));
  }
  pixels.setColorSpace(std::move(space));
  return SkImages::RasterFromPixmap(
      pixels, [](const void *, void *held) { static_cast<SkImage *>(held)->unref(); },
      SkRef(image.get()));
}
} // namespace desktop::drawing
