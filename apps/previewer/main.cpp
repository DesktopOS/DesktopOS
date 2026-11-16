/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Decoding pictures and reading text for a preview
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
#include <cstring>
#include <exception>
#include <fcntl.h>
#include <preview.capnp.h>
#include <string_view>
#include <sys/stat.h>
#include <text/utf8.h>
#include <ui/files/preview.h>
#include <unistd.h>
#include <vector>

// Decodes one picture, or reads the text a file holds, for a program showing a preview of it, so
// that the program, which may see every file a person has, parses none of a file's contents itself.
// The program starts it restricted to reading that one file, with no other service, and ends it if
// it does not answer. See library/ui/files.md#previews.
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

// The file's contents, or null with why not, and its size: all of it, or for a file larger than
// kLargestFile, which is no picture to decode, the start of it, which may be text to show.
sk_sp<SkData> readFile(const char *path, ::PreviewStatus &why, uint64_t &length) {
  const int descriptor = ::open(path, O_RDONLY);
  if (descriptor < 0) {
    why = ::PreviewStatus::MISSING;
    return nullptr;
  }
  sk_sp<SkData> contents;
  struct stat information{};
  if (::fstat(descriptor, &information) != 0 || !S_ISREG(information.st_mode)) {
    why = ::PreviewStatus::MISSING;
  } else {
    length = static_cast<uint64_t>(information.st_size);
    auto size = static_cast<size_t>(std::min<uint64_t>(
        length, length > kLargestFile ? static_cast<uint64_t>(kLargestPreviewText) : kLargestFile));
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

// `bytes` without a UTF-8 sequence that the end of what was read cut off.
std::string_view uncut(std::string_view bytes) {
  for (size_t back = 1; back <= std::min<size_t>(3, bytes.size()); ++back) {
    auto lead = static_cast<uint8_t>(bytes[bytes.size() - back]);
    if ((lead & 0xc0) == 0x80) {
      continue;
    }
    size_t length = (lead & 0xe0) == 0xc0   ? 2
                    : (lead & 0xf0) == 0xe0 ? 3
                    : (lead & 0xf8) == 0xf0 ? 4
                                            : 1;
    return length > back ? bytes.substr(0, bytes.size() - back) : bytes;
  }
  return bytes;
}

// Whether `bytes` are text: there are some, none is NUL, and no more than one in a hundred is a
// byte that is not UTF-8 or a control character other than white space, backspace and escape, as a
// text in another encoding or a terminal's log may have a few.
bool isText(std::string_view bytes) {
  if (bytes.empty()) {
    return false;
  }
  size_t odd = 0;
  for (size_t offset = 0; offset < bytes.size();) {
    char32_t malformed = 0;
    auto character = text::next(bytes, offset, &malformed);
    if (malformed) {
      ++odd;
    } else if (character == 0) {
      return false;
    } else if ((character < 0x20 &&
                !std::strchr("\t\n\r\f\v\b\x1b", static_cast<int>(character))) ||
               character == 0x7f) {
      ++odd;
    }
  }
  return odd * 100 <= bytes.size();
}

// Gives the start of `contents`, a file `length` bytes long, as text when it is text, in pages,
// saying so in `answer`: without a byte order mark, and with each line ending a newline.
bool giveText(const SkData &contents, uint64_t length, ::PreviewAnswer::Builder answer,
              Pages &pages) {
  std::string_view bytes(static_cast<const char *>(contents.data()), contents.size());
  auto cut = bytes.size() > kLargestPreviewText || bytes.size() < length;
  bytes = bytes.substr(0, kLargestPreviewText);
  if (cut) {
    bytes = uncut(bytes);
  }
  if (bytes.starts_with("\xef\xbb\xbf")) {
    bytes.remove_prefix(3);
  }
  if (!isText(bytes) || !pages.make(bytes.size())) {
    return false;
  }
  auto *into = reinterpret_cast<char *>(pages.address);
  size_t given = 0;
  for (size_t at = 0; at < bytes.size(); ++at) {
    if (bytes[at] != '\r') {
      into[given++] = bytes[at];
    } else if (at + 1 == bytes.size() || bytes[at + 1] != '\n') {
      into[given++] = '\n';
    }
  }
  answer.setFormat("Text");
  answer.setText(static_cast<uint32_t>(given));
  answer.setPartial(cut);
  return true;
}

// Decodes the picture at `path` into pages no larger than `width` by `height`, or gives the text it
// holds, saying what it is in `answer`, and how it went.
::PreviewStatus decode(const char *path, uint32_t width, uint32_t height,
                       ::PreviewAnswer::Builder answer, Pages &pages) {
  auto why = ::PreviewStatus::FAILED;
  uint64_t length = 0;
  auto encoded = readFile(path, why, length);
  if (!encoded) {
    return why;
  }
  // Any decoder Skia was built with, rather than a list naming them.
  auto codec = SkCodec::MakeFromData(encoded);
  if (!codec) {
    return giveText(*encoded, length, answer, pages) ? ::PreviewStatus::DECODED
                                                     : ::PreviewStatus::UNKNOWN;
  }
  answer.setFormat(nameOf(codec->getEncodedFormat()));
  if (length > kLargestFile) {
    return ::PreviewStatus::TOO_LARGE;
  }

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
