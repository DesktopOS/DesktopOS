/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The picture on the desktop
 *   Desktop Core Program
 **********************************************************/
#include "wallpaper.h"
#include "include/codec/SkCodec.h"
#include "include/codec/SkEncodedOrigin.h"
#include "include/codec/SkPixmapUtils.h"
#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkPaint.h"
#include "include/core/SkShader.h"
#include "include/core/SkSurface.h"
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <drawing/skia.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace desktop::compositor {
namespace {
using Placement = ui::Wallpaper::Placement;

// How much of a picture's upright size the placement draws on this output, at most one.
float reductionFor(SkISize picture, const Output &output, Placement placement) {
  auto across = static_cast<float>(output.width) / static_cast<float>(picture.width());
  auto down = static_cast<float>(output.height) / static_cast<float>(picture.height());
  float needed = 1;
  switch (placement) {
  case Placement::kFill:
  case Placement::kStretch:
    needed = std::max(across, down);
    break;
  case Placement::kFit:
    needed = std::min(across, down);
    break;
  case Placement::kCenter:
  case Placement::kTile:
    needed = static_cast<float>(output.scale) / static_cast<float>(kUnitScale);
    break;
  }
  return std::min(needed, 1.0f);
}

sk_sp<SkImage> decode(sk_sp<SkData> encoded, const Output &output, Placement placement,
                      std::string &why) {
  // Any decoder Skia was built with, rather than a list naming them, since the host build used by
  // the tests has only BMP.
  auto codec = SkCodec::MakeFromData(std::move(encoded));
  if (!codec) {
    why = "it is not a PNG, JPEG or BMP image";
    return nullptr;
  }

  auto origin = codec->getOrigin();
  auto size = codec->dimensions();
  auto upright =
      SkEncodedOriginSwapsWidthHeight(origin) ? SkISize{size.height(), size.width()} : size;
  if (upright.isEmpty()) {
    why = "it is empty";
    return nullptr;
  }

  // libjpeg-turbo reduces by eighths, and Skia picks the nearest, which may be up to a sixteenth
  // below what was asked. Asking that much more never leaves the picture to be enlarged again.
  // Other formats decode whole.
  if (auto reduction = reductionFor(upright, output, placement); reduction < 1) {
    size = codec->getScaledDimensions(std::min(reduction + 0.0625f, 1.0f));
  }
  if (static_cast<uint64_t>(size.width()) * static_cast<uint64_t>(size.height()) >
      kLargestWallpaperPixels) {
    why = "it is " + std::to_string(size.width()) + "x" + std::to_string(size.height()) +
          ", more than " + std::to_string(kLargestWallpaperPixels) + " pixels";
    return nullptr;
  }

  // In sRGB, converted from the profile the file carries, if it carries one, as windows that say
  // nothing are sRGB; composition converts it on from there.
  SkBitmap pixels;
  if (!pixels.tryAllocPixels(
          SkImageInfo::MakeN32Premul(size.width(), size.height(), SkColorSpace::MakeSRGB()))) {
    why = "there is no memory for its " + std::to_string(size.width()) + "x" +
          std::to_string(size.height()) + " pixels";
    return nullptr;
  }
  auto result = codec->getPixels(pixels.pixmap());
  // A truncated or damaged file has decoded what it could, and the rest is filled.
  if (result != SkCodec::kSuccess && result != SkCodec::kIncompleteInput &&
      result != SkCodec::kErrorInInput) {
    why = std::string("it did not decode (") + SkCodec::ResultToString(result) + ")";
    return nullptr;
  }

  if (origin != kTopLeft_SkEncodedOrigin) {
    auto turned =
        SkEncodedOriginSwapsWidthHeight(origin) ? SkISize{size.height(), size.width()} : size;
    SkBitmap oriented;
    if (!oriented.tryAllocPixels(pixels.info().makeDimensions(turned)) ||
        !SkPixmapUtils::Orient(oriented.pixmap(), pixels.pixmap(), origin)) {
      why = "it could not be turned upright";
      return nullptr;
    }
    pixels = std::move(oriented);
  }

  pixels.setImmutable();
  return pixels.asImage();
}
} // namespace

sk_sp<SkData> readWallpaper(const std::string &path, std::string &why) {
  int descriptor = open(path.c_str(), O_RDONLY);
  if (descriptor < 0) {
    why = std::strerror(errno);
    return nullptr;
  }

  sk_sp<SkData> contents;
  struct stat status{};
  if (fstat(descriptor, &status) != 0) {
    why = std::strerror(errno);
  } else if (!S_ISREG(status.st_mode)) {
    why = "it is not a file";
  } else if (static_cast<uint64_t>(status.st_size) > kLargestWallpaperFile) {
    why = "it is larger than " + std::to_string(kLargestWallpaperFile >> 20) + " MiB";
  } else {
    auto size = static_cast<size_t>(status.st_size);
    auto data = SkData::MakeUninitialized(size);
    auto *into = static_cast<uint8_t *>(data->writable_data());
    size_t done = 0;
    while (done < size) {
      auto got = read(descriptor, into + done, size - done);
      if (got < 0 && errno == EINTR) {
        continue;
      }
      if (got <= 0) {
        why = got < 0 ? std::strerror(errno) : "it became shorter while it was read";
        break;
      }
      done += static_cast<size_t>(got);
    }
    if (done == size) {
      contents = std::move(data);
    }
  }

  close(descriptor);
  return contents;
}

sk_sp<SkImage> composeWallpaper(sk_sp<SkData> encoded, const Output &output, Placement placement,
                                uint32_t color, std::string &why) {
  auto picture = decode(std::move(encoded), output, placement, why);
  if (!picture) {
    return nullptr;
  }
  auto composed = composeWallpaper(picture, output, placement, color);
  if (!composed) {
    why = "there is no memory for a " + std::to_string(output.width) + "x" +
          std::to_string(output.height) + " desktop";
  }
  return composed;
}

sk_sp<SkImage> composeWallpaper(const sk_sp<SkImage> &picture, const Output &output,
                                Placement placement, uint32_t color) {
  auto width = static_cast<int>(output.width);
  auto height = static_cast<int>(output.height);
  auto surface = SkSurfaces::Raster(
      SkImageInfo::MakeN32(width, height, kOpaque_SkAlphaType, SkColorSpace::MakeSRGB()));
  if (!surface) {
    return nullptr;
  }
  auto *canvas = surface->getCanvas();
  canvas->clear(drawing::opaque(color));

  // Mipmaps keep a large reduction from skipping pixels; enlarging uses the full-size level.
  auto source = picture->withDefaultMipmaps();
  SkSamplingOptions sampling(SkFilterMode::kLinear, SkMipmapMode::kLinear);
  auto pictureWidth = static_cast<float>(picture->width());
  auto pictureHeight = static_cast<float>(picture->height());
  auto across = static_cast<float>(width) / pictureWidth;
  auto down = static_cast<float>(height) / pictureHeight;
  auto unit = static_cast<float>(output.scale) / static_cast<float>(kUnitScale);

  if (placement == Placement::kTile) {
    SkPaint paint;
    paint.setShader(source->makeShader(SkTileMode::kRepeat, SkTileMode::kRepeat, sampling,
                                       SkMatrix::Scale(unit, unit)));
    canvas->drawPaint(paint);
    return surface->makeImageSnapshot();
  }

  SkRect where = SkRect::MakeIWH(width, height);
  if (placement != Placement::kStretch) {
    auto factor = placement == Placement::kFill  ? std::max(across, down)
                  : placement == Placement::kFit ? std::min(across, down)
                                                 : unit;
    // Centered on a whole pixel, so a picture drawn at its own size is copied exactly.
    auto drawnWidth = pictureWidth * factor;
    auto drawnHeight = pictureHeight * factor;
    where = SkRect::MakeXYWH(std::round((static_cast<float>(width) - drawnWidth) / 2),
                             std::round((static_cast<float>(height) - drawnHeight) / 2), drawnWidth,
                             drawnHeight);
  }
  canvas->drawImageRect(source, where, sampling);
  return surface->makeImageSnapshot();
}
} // namespace desktop::compositor
