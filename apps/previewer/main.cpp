/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Decoding pictures for a preview
 *   Desktop Applications
 **********************************************************/
#include "include/codec/SkCodec.h"
#include "include/codec/SkEncodedImageFormat.h"
#include "include/codec/SkEncodedOrigin.h"
#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkData.h"
#include "include/core/SkImage.h"
#include "include/core/SkSamplingOptions.h"
#include "include/core/SkSurface.h"
#include <algorithm>
#include <base/channel.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/vmar.h>
#include <capnp/message.h>
#include <capnp/serialize.h>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <exception>
#include <fcntl.h>
#include <preview.capnp.h>
#include <sys/stat.h>
#include <ui/files/preview.h>
#include <unistd.h>
#include <vector>

// Decodes one picture for a program showing a preview of it, so that the program, which may see
// every file a person has, parses none of a file's contents itself. The program starts it
// restricted to reading that one file, with no other service, and ends it if it does not answer.
// See library/ui/files.md#previews.
namespace desktop::ui::files {
namespace {

// A file larger than this is not read, and a picture with more pixels than this is not decoded:
// 256 MiB of them at four bytes each.
constexpr uint64_t kLargestFile = 128ull << 20;
constexpr uint64_t kLargestPixels = 64ull << 20;

// The largest size a program may ask for, across or down.
constexpr uint32_t kLargestSide = 16384;

const char *nameOf(SkEncodedImageFormat format) {
  switch (format) {
  case SkEncodedImageFormat::kBMP:
    return "BMP";
  case SkEncodedImageFormat::kGIF:
    return "GIF";
  case SkEncodedImageFormat::kICO:
    return "ICO";
  case SkEncodedImageFormat::kJPEG:
    return "JPEG";
  case SkEncodedImageFormat::kPNG:
    return "PNG";
  case SkEncodedImageFormat::kWBMP:
    return "WBMP";
  case SkEncodedImageFormat::kWEBP:
    return "WebP";
  case SkEncodedImageFormat::kAVIF:
    return "AVIF";
  default:
    return "";
  }
}

// The file's contents, or null with why not.
sk_sp<SkData> readFile(const char *path, ::PreviewStatus &why) {
  const int descriptor = ::open(path, O_RDONLY);
  if (descriptor < 0) {
    why = ::PreviewStatus::MISSING;
    return nullptr;
  }
  sk_sp<SkData> contents;
  struct stat information{};
  if (::fstat(descriptor, &information) != 0 || !S_ISREG(information.st_mode)) {
    why = ::PreviewStatus::MISSING;
  } else if (static_cast<uint64_t>(information.st_size) > kLargestFile) {
    why = ::PreviewStatus::TOO_LARGE;
  } else {
    auto size = static_cast<size_t>(information.st_size);
    auto data = SkData::MakeUninitialized(size);
    auto *into = static_cast<uint8_t *>(data->writable_data());
    size_t done = 0;
    while (done < size) {
      auto got = ::read(descriptor, into + done, size - done);
      if (got < 0 && errno == EINTR) {
        continue;
      }
      if (got <= 0) {
        break;
      }
      done += static_cast<size_t>(got);
    }
    // A file that shrank while it was read is decoded as far as it went.
    contents = done == size ? std::move(data) : SkData::MakeWithCopy(into, done);
  }
  ::close(descriptor);
  return contents;
}

// Pages to hold the pixels given, mapped into this process to be written.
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

// Decodes the picture at `path` into pages no larger than `width` by `height`, saying what it is in
// `answer`, and how it went.
::PreviewStatus decode(const char *path, uint32_t width, uint32_t height,
                       ::PreviewAnswer::Builder answer, Pages &pages) {
  auto why = ::PreviewStatus::FAILED;
  auto encoded = readFile(path, why);
  if (!encoded) {
    return why;
  }
  // Any decoder Skia was built with, rather than a list naming them.
  auto codec = SkCodec::MakeFromData(std::move(encoded));
  if (!codec) {
    return ::PreviewStatus::UNKNOWN;
  }
  answer.setFormat(nameOf(codec->getEncodedFormat()));

  auto origin = codec->getOrigin();
  auto turned = SkEncodedOriginSwapsWidthHeight(origin);
  auto size = codec->dimensions();
  auto upright = turned ? SkISize{size.height(), size.width()} : size;
  if (upright.isEmpty()) {
    return ::PreviewStatus::FAILED;
  }
  answer.setWidth(static_cast<uint32_t>(upright.width()));
  answer.setHeight(static_cast<uint32_t>(upright.height()));

  // As large as fits what was asked for, upright, and the same as it is turned in the file.
  auto shrink = std::min({1.0, static_cast<double>(width) / upright.width(),
                          static_cast<double>(height) / upright.height()});
  auto across = std::clamp(static_cast<int>(std::lround(upright.width() * shrink)), 1,
                           static_cast<int>(width));
  auto down = std::clamp(static_cast<int>(std::lround(upright.height() * shrink)), 1,
                         static_cast<int>(height));
  auto given = SkImageInfo::MakeN32Premul(across, down);
  auto stored = turned ? SkISize{down, across} : SkISize{across, down};

  // libjpeg-turbo decodes smaller by eighths, and Skia picks the nearest, which may be up to a
  // sixteenth below what was asked; asking that much more never leaves the picture to be enlarged
  // again. Other formats decode whole.
  auto decoded = size;
  if (shrink < 1) {
    decoded = codec->getScaledDimensions(static_cast<float>(std::min(shrink + 0.0625, 1.0)));
  }
  if (static_cast<uint64_t>(decoded.width()) * static_cast<uint64_t>(decoded.height()) >
      kLargestPixels) {
    return ::PreviewStatus::TOO_LARGE;
  }

  if (!pages.make(given.computeMinByteSize())) {
    return ::PreviewStatus::TOO_LARGE;
  }
  auto *pixels = reinterpret_cast<void *>(pages.address);
  answer.setPixelWidth(static_cast<uint32_t>(across));
  answer.setPixelHeight(static_cast<uint32_t>(down));
  answer.setRowBytes(static_cast<uint32_t>(given.minRowBytes()));

  // A truncated or damaged file has decoded what it could, and the rest is left clear.
  auto decodedWell = [](SkCodec::Result result) {
    return result == SkCodec::kSuccess || result == SkCodec::kIncompleteInput ||
           result == SkCodec::kErrorInInput;
  };

  // Decoded as it is to be given, straight into the pages.
  if (decoded == given.dimensions() && origin == kTopLeft_SkEncodedOrigin) {
    return decodedWell(codec->getPixels(given, pixels, given.minRowBytes()))
               ? ::PreviewStatus::DECODED
               : ::PreviewStatus::FAILED;
  }

  // Otherwise decoded whole, or as near as the decoder comes, and then drawn into the pages turned
  // upright and made smaller, smoothed through mipmaps where it shrinks much.
  SkBitmap whole;
  if (!whole.tryAllocPixels(SkImageInfo::MakeN32Premul(decoded.width(), decoded.height()))) {
    return ::PreviewStatus::TOO_LARGE;
  }
  if (!decodedWell(codec->getPixels(whole.pixmap()))) {
    return ::PreviewStatus::FAILED;
  }
  whole.setImmutable();
  auto surface = SkSurfaces::WrapPixels(given, pixels, given.minRowBytes());
  if (!surface) {
    return ::PreviewStatus::FAILED;
  }
  auto *canvas = surface->getCanvas();
  canvas->clear(SK_ColorTRANSPARENT);
  canvas->concat(SkEncodedOriginToMatrix(origin, across, down));
  SkPaint copy;
  copy.setBlendMode(SkBlendMode::kSrc);
  canvas->drawImageRect(whole.asImage(), SkRect::Make(stored),
                        SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &copy);
  return ::PreviewStatus::DECODED;
}

int run() {
  base::Channel channel(
      ChannelHandle(static_cast<uint64_t>(base::takeStartupHandle(kPreviewStartupHandle))));
  if (!channel.valid()) {
    std::fprintf(stderr, "Previewer is started by a program showing a preview.\n");
    return 2;
  }

  std::vector<capnp::word> words(65536 / sizeof(capnp::word));
  auto size = words.size() * sizeof(capnp::word);
  size_t handles = 0;
  if (!channel.tryRead(words.data(), &size, nullptr, &handles)) {
    return 1;
  }
  capnp::FlatArrayMessageReader reader(kj::arrayPtr(words.data(), size / sizeof(capnp::word)));
  auto request = reader.getRoot<::PreviewRequest>();
  auto width = std::min(request.getWidth(), kLargestSide);
  auto height = std::min(request.getHeight(), kLargestSide);

  capnp::MallocMessageBuilder builder;
  auto answer = builder.initRoot<::PreviewAnswer>();
  Pages pages;
  auto status = (width == 0 || height == 0)
                    ? ::PreviewStatus::FAILED
                    : decode(request.getPath().cStr(), width, height, answer, pages);
  answer.setStatus(status);

  auto flat = capnp::messageToFlatArray(builder);
  auto bytes = flat.size() * sizeof(capnp::word);
  if (status != ::PreviewStatus::DECODED) {
    channel.write(flat.begin(), bytes);
    return 0;
  }
  // Given to be read only, though this ends once it has answered.
  auto shared = pages.pageset.duplicate(PagesetRights::kTransfer | PagesetRights::kObserve |
                                        PagesetRights::kRead);
  Handle handle(static_cast<uint64_t>(shared.release()));
  channel.write(flat.begin(), bytes, &handle, 1);
  return 0;
}
} // namespace
} // namespace desktop::ui::files

int main(int, char *[], char *[]) {
  try {
    return desktop::ui::files::run();
  } catch (const std::exception &) {
    return 1;
  }
}
