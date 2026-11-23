/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Decoding pictures and reading text for a preview
 *   Desktop Applications
 **********************************************************/
#include "include/codec/SkCodec.h"
#include "include/codec/SkCodecAnimation.h"
#include "include/codec/SkEncodedImageFormat.h"
#include "include/codec/SkEncodedOrigin.h"
#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkData.h"
#include "include/core/SkImage.h"
#include "include/core/SkSamplingOptions.h"
#include "include/core/SkSurface.h"
#include <algorithm>
#include <base/channel.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/vmar.h>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <drawing/raster.h>
#include <exception>
#include <fcntl.h>
#include <memory>
#include <preview.capnp.h>
#include <preview.rpc.h>
#include <string_view>
#include <sys/stat.h>
#include <text/utf8.h>
#include <ui/files/preview.h>
#include <unistd.h>

#include "extensions.h"
#include "previewer.h"

// Shows what one file holds, for a program showing a preview of it: its picture, an animation's
// frames one after another, or its text, so that the program, which may see every file a person
// has, parses none of a file's contents itself. The program starts it restricted to reading that
// one file, with no other service, and ends it when the preview moves on, or if it does not answer.
// See library/ui/files.md#previews.
namespace desktop::ui::files::previewer {
namespace {

// How far a film or recording is read ahead of where it plays (media::ReadAhead): as many bytes as
// it plays in kAheadFor on average, so a share whose network stalls for a while holds nothing up,
// but no less than kLeastAhead, nor more than kMostAhead, a few seconds of the densest film.
constexpr media::Time kAheadFor = 10000000;
constexpr uint64_t kLeastAhead = 4 * 1024 * 1024;
constexpr uint64_t kMostAhead = 64 * 1024 * 1024;

uint64_t aheadFor(uint64_t length, media::Time duration) {
  if (duration <= 0) {
    return kLeastAhead;
  }
  auto perSecond = static_cast<double>(length) * 1000000.0 / static_cast<double>(duration);
  return std::clamp(static_cast<uint64_t>(perSecond * static_cast<double>(kAheadFor) / 1000000.0),
                    kLeastAhead, kMostAhead);
}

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
bool giveText(const SkData &contents, uint64_t length, ::Preview::OpenResults::Builder answer,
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

// How long a frame shows, in milliseconds: as long as it says, except that one saying 10 or less
// shows for a tenth of a second, as browsers show them, since many GIFs say 0 and mean "soon".
uint32_t durationOf(const SkCodec::FrameInfo &frame) {
  return frame.fDuration <= 10 ? 100u : static_cast<uint32_t>(frame.fDuration);
}

// A truncated or damaged file has decoded what it could, and the rest is left clear.
bool decodedWell(SkCodec::Result result) {
  return result == SkCodec::kSuccess || result == SkCodec::kIncompleteInput ||
         result == SkCodec::kErrorInInput;
}

// The file this helper shows, which it keeps open between calls: what open() found, and for an
// animation, the frame it decoded last.
class Shown {
public:
  explicit Shown(base::Executor &executor) : executor_(executor) {}

  // Reads the file at `path` and gives the first of what it holds, no larger than `width` by
  // `height` pixels, in pages, saying what it is in `answer`, and how it went.
  ::PreviewStatus open(const char *path, const Asked &asked, ::Preview::OpenResults::Builder answer,
                       Pages &pages);

  // The animation's next frame, in pages.
  ::PreviewStatus nextFrame(::Preview::NextFrameResults::Builder answer, Pages &pages);

  // A document's page, in pages.
  ::PreviewStatus page(uint32_t index, ::Preview::PageResults::Builder answer, Pages &pages) {
    return document_ ? document_->page(index, answer, pages) : ::PreviewStatus::FAILED;
  }

private:
  std::optional<::PreviewStatus> openMedia(const char *path, const Asked &asked,
                                           ::Preview::OpenResults::Builder answer, Pages &pages);
  ::PreviewStatus openPicture(const Asked &asked, ::Preview::OpenResults::Builder answer,
                              Pages &pages);
  ::PreviewStatus decodePicture(::Preview::OpenResults::Builder answer, Pages &pages);
  bool decodeFrame(int index);
  bool giveComposed(Pages &pages);

  sk_sp<SkData> encoded_;
  std::unique_ptr<SkCodec> codec_;
  SkEncodedOrigin origin_ = kTopLeft_SkEncodedOrigin;

  // How the picture is given: its pixels' size, layout and color space and the primaries that make
  // it, and the size they are drawn at before being turned upright.
  SkImageInfo given_;
  display::color::Primaries primaries_ = display::color::kSrgb;
  SkISize stored_;

  // An animation's frames, each drawn over what the frames before it left, at the codec's own size;
  // the frame they show, or -1; the frame to give next; how many times the frames have been shown
  // in full, and how many more times they repeat, or -1 for ever.
  int frames_ = 0;
  SkBitmap composed_;
  int composedFrame_ = -1;
  int next_ = 0;
  int played_ = 0;
  int repetitions_ = 0;

  // A document, which stays open to draw its pages.
  std::unique_ptr<Document> document_;

public:
  // A recording, which plays when asked, or a film, which plays its own.
  std::unique_ptr<Player> player_;
  std::unique_ptr<Movie> movie_;

private:
  base::Executor &executor_;
};

// A film or recording in a container the media engine reads, which is read where it is rather than
// whole, since a film is often far larger than any picture; nothing for anything else.
std::optional<::PreviewStatus> Shown::openMedia(const char *path, const Asked &asked,
                                                ::Preview::OpenResults::Builder answer,
                                                Pages &pages) {
  auto file = media::openFile(path);
  if (!file) {
    return std::nullopt;
  }
  uint8_t head[media::kIdentifiedHead] = {};
  auto size = static_cast<size_t>(std::min<uint64_t>(file->length(), sizeof(head)));
  auto type = file->read(0, head, size) ? media::identify({head, size}) : std::string_view();
  if (type.empty()) {
    return std::nullopt;
  }
  // Read ahead once it plays, as far as its length and how much of the file that takes say, which
  // reading its container tells.
  auto ahead = media::readAhead(file);
  std::shared_ptr<media::Source> source = ahead ? std::shared_ptr<media::Source>(ahead) : file;
  // The engine's own reader, or else a media extension's; a container neither reads is named, with
  // nothing to show.
  std::shared_ptr<media::Container> container = media::open(source);
  if (!container) {
    container = openExtensionContainer(source, type);
  }
  if (!container) {
    answer.setFormat(media::shownNameOf(type));
    return ::PreviewStatus::UNKNOWN;
  }
  if (ahead) {
    ahead->window(aheadFor(source->length(), container->duration));
  }
  std::optional<size_t> video, sound;
  for (size_t index = 0; index < container->tracks.size(); ++index) {
    auto &chosen = container->tracks[index].video ? video : sound;
    if (!chosen) {
      chosen = index;
    }
  }
  const auto &tags = container->tags;
  if (video) {
    // The container and its codecs, such as "MP4, H.264, AAC".
    auto format = container->format + ", " + media::nameOf(container->tracks[*video].codec);
    if (sound && container->tracks[*sound].codec != media::Codec::kUnknown) {
      format += std::string(", ") + media::nameOf(container->tracks[*sound].codec);
    }
    answer.setFormat(format);
    answer.setKind(::PreviewKind::VIDEO);
    answer.setTitle(tags.title.substr(0, 200));
    // As many as the processors run at once, which each decoder caps as it can use: AV1's at eight,
    // the others at four.
    auto threads = std::clamp(std::thread::hardware_concurrency(), 2u, 8u);
    const auto &track = container->tracks[*video];
    auto decoder = media::openVideo(track, threads);
    if (!decoder) {
      decoder = openExtensionVideo(track, threads);
    }
    if (!decoder) {
      return ::PreviewStatus::UNKNOWN;
    }
    std::unique_ptr<Player> player;
    if (sound) {
      if (auto decoded = openContainerSound(container, *sound)) {
        player = std::make_unique<Player>(executor_, std::move(decoded));
      }
    }
    movie_ = std::make_unique<Movie>(executor_, container, *video, std::move(decoder),
                                     std::move(player));
    return movie_->open(asked, answer, pages);
  }
  if (!sound) {
    return std::nullopt;
  }
  answer.setKind(::PreviewKind::SOUND);
  auto decoder = openContainerSound(container, *sound);
  if (!decoder) {
    answer.setFormat(container->format + ", " + media::nameOf(container->tracks[*sound].codec));
    return ::PreviewStatus::UNKNOWN;
  }
  answer.setFormat(decoder->format);
  answer.setTitle(tags.title.substr(0, 200));
  answer.setArtist(tags.artist.substr(0, 200));
  answer.setAlbum(tags.album.substr(0, 200));
  player_ = std::make_unique<Player>(executor_, std::move(decoder));
  answer.setLength(player_->milliseconds(player_->decoder().frames));
  SkImageInfo given;
  if (!tags.picture.empty() && drawCover(tags.picture, asked, given, pages)) {
    setPixels(answer.initPixels(), given);
  } else {
    pages = Pages();
  }
  return ::PreviewStatus::DECODED;
}

::PreviewStatus Shown::open(const char *path, const Asked &asked,
                            ::Preview::OpenResults::Builder answer, Pages &pages) {
  if (auto shown = openMedia(path, asked, answer, pages)) {
    return *shown;
  }
  auto why = ::PreviewStatus::FAILED;
  uint64_t length = 0;
  encoded_ = readFile(path, why, length);
  if (!encoded_) {
    return why;
  }
  // Any decoder Skia was built with, rather than a list naming them.
  codec_ = SkCodec::MakeFromData(encoded_);
  if (!codec_) {
    if (length <= kLargestFile && isFont(*encoded_)) {
      auto shown = showFont(encoded_, asked, answer, pages);
      if (shown != ::PreviewStatus::UNKNOWN) {
        return shown;
      }
    }
    if (isDocument(*encoded_)) {
      if (length > kLargestFile) {
        answer.setKind(::PreviewKind::DOCUMENT);
        answer.setFormat("PDF");
        return ::PreviewStatus::TOO_LARGE;
      }
      document_ = std::make_unique<Document>();
      return document_->open(encoded_, asked, answer, pages);
    }
    if (length <= kLargestFile && isSvg(*encoded_)) {
      auto shown = showSvg(encoded_, asked, answer, pages);
      if (shown != ::PreviewStatus::UNKNOWN) {
        return shown;
      }
    }
    if (length <= kLargestFile) {
      Tags tags;
      if (auto decoder = openSound(*encoded_, tags)) {
        answer.setKind(::PreviewKind::SOUND);
        answer.setFormat(decoder->format);
        answer.setTitle(tags.title.substr(0, 200));
        answer.setArtist(tags.artist.substr(0, 200));
        answer.setAlbum(tags.album.substr(0, 200));
        player_ = std::make_unique<Player>(executor_, std::move(decoder));
        answer.setLength(player_->milliseconds(player_->decoder().frames));
        SkImageInfo given;
        if (!tags.picture.empty() && drawCover(tags.picture, asked, given, pages)) {
          setPixels(answer.initPixels(), given);
        } else {
          pages = Pages();
        }
        return ::PreviewStatus::DECODED;
      }
    }
    if (length <= kLargestFile) {
      // A document kept as a Zip archive of its parts shows the picture it carries, or, carrying
      // none, says only what it is, rather than listing its parts.
      auto carried = showCarried(*encoded_, answer, [&](sk_sp<SkData> picture) {
        encoded_ = std::move(picture);
        codec_ = SkCodec::MakeFromData(encoded_);
        return codec_ ? openPicture(asked, answer, pages) : ::PreviewStatus::UNKNOWN;
      });
      if (carried == ::PreviewStatus::DECODED || answer.getFormat().size() > 0) {
        return carried;
      }
    }
    if (length <= kLargestFile) {
      auto listed = showArchive(*encoded_, answer, pages);
      if (listed != ::PreviewStatus::UNKNOWN) {
        return listed;
      }
    }
    if (!giveText(*encoded_, length, answer, pages)) {
      return ::PreviewStatus::UNKNOWN;
    }
    answer.setKind(::PreviewKind::TEXT);
    return ::PreviewStatus::DECODED;
  }
  answer.setFormat(nameOf(codec_->getEncodedFormat()));
  if (length > kLargestFile) {
    return ::PreviewStatus::TOO_LARGE;
  }
  return openPicture(asked, answer, pages);
}

// Decodes the picture codec_ reads, as open() answers it: its first frame for an animation, which
// nextFrame() gives the rest of.
::PreviewStatus Shown::openPicture(const Asked &asked, ::Preview::OpenResults::Builder answer,
                                   Pages &pages) {
  auto width = asked.width;
  auto height = asked.height;
  origin_ = codec_->getOrigin();
  auto turned = SkEncodedOriginSwapsWidthHeight(origin_);
  auto size = codec_->dimensions();
  auto upright = turned ? SkISize{size.height(), size.width()} : size;
  if (upright.isEmpty()) {
    return ::PreviewStatus::FAILED;
  }
  answer.setWidth(static_cast<uint32_t>(upright.width()));
  answer.setHeight(static_cast<uint32_t>(upright.height()));

  // As large as fits what was asked for, upright, and the same as it is turned in the file. Pixels
  // are given in the space asked for, converted from the one the file names, or from sRGB if it
  // names none.
  auto shrink = std::min({1.0, static_cast<double>(width) / upright.width(),
                          static_cast<double>(height) / upright.height()});
  auto across = std::clamp(static_cast<int>(std::lround(upright.width() * shrink)), 1,
                           static_cast<int>(width));
  auto down = std::clamp(static_cast<int>(std::lround(upright.height() * shrink)), 1,
                         static_cast<int>(height));
  auto space = drawing::spaceOf(asked.primaries);
  primaries_ = space ? asked.primaries : display::color::kSrgb;
  given_ = SkImageInfo::MakeN32Premul(across, down, space ? space : SkColorSpace::MakeSRGB());
  stored_ = turned ? SkISize{down, across} : SkISize{across, down};

  frames_ = codec_->getFrameCount();
  if (frames_ <= 1) {
    answer.setKind(::PreviewKind::PICTURE);
    return decodePicture(answer, pages);
  }

  // An animation, decoded whole a frame at a time and then made smaller, since the codecs that
  // animate decode nothing smaller.
  answer.setKind(::PreviewKind::ANIMATION);
  if (static_cast<uint64_t>(size.width()) * static_cast<uint64_t>(size.height()) > kLargestPixels) {
    return ::PreviewStatus::TOO_LARGE;
  }
  if (!composed_.tryAllocPixels(
          SkImageInfo::MakeN32Premul(size.width(), size.height(), given_.refColorSpace()))) {
    return ::PreviewStatus::TOO_LARGE;
  }
  repetitions_ = codec_->getRepetitionCount();
  SkCodec::FrameInfo first;
  if (!codec_->getFrameInfo(0, &first) || !decodeFrame(0)) {
    return ::PreviewStatus::FAILED;
  }
  if (!giveComposed(pages)) {
    return ::PreviewStatus::TOO_LARGE;
  }
  setPixels(answer.initPixels(), given_, primaries_);
  answer.setDuration(durationOf(first));
  next_ = 1;
  return ::PreviewStatus::DECODED;
}

// Decodes a still picture straight into pages at the size given, or decoded whole and then made
// smaller.
::PreviewStatus Shown::decodePicture(::Preview::OpenResults::Builder answer, Pages &pages) {
  // libjpeg-turbo decodes smaller by eighths, and Skia picks the nearest, which may be up to a
  // sixteenth below what was asked; asking that much more never leaves the picture to be enlarged
  // again. Other formats decode whole.
  auto size = codec_->dimensions();
  auto shrink = static_cast<double>(stored_.width()) / size.width();
  auto decoded = size;
  if (shrink < 1) {
    decoded = codec_->getScaledDimensions(static_cast<float>(std::min(shrink + 0.0625, 1.0)));
  }
  if (static_cast<uint64_t>(decoded.width()) * static_cast<uint64_t>(decoded.height()) >
      kLargestPixels) {
    return ::PreviewStatus::TOO_LARGE;
  }

  if (!pages.make(given_.computeMinByteSize())) {
    return ::PreviewStatus::TOO_LARGE;
  }
  setPixels(answer.initPixels(), given_, primaries_);

  // Decoded as it is to be given, straight into the pages.
  if (decoded == given_.dimensions() && origin_ == kTopLeft_SkEncodedOrigin) {
    return decodedWell(codec_->getPixels(given_, reinterpret_cast<void *>(pages.address),
                                         given_.minRowBytes()))
               ? ::PreviewStatus::DECODED
               : ::PreviewStatus::FAILED;
  }

  // Otherwise decoded whole, or as near as the decoder comes, and then drawn into the pages.
  if (!composed_.tryAllocPixels(
          SkImageInfo::MakeN32Premul(decoded.width(), decoded.height(), given_.refColorSpace()))) {
    return ::PreviewStatus::TOO_LARGE;
  }
  if (!decodedWell(codec_->getPixels(composed_.pixmap()))) {
    return ::PreviewStatus::FAILED;
  }
  return giveComposed(pages) ? ::PreviewStatus::DECODED : ::PreviewStatus::FAILED;
}

// Decodes frame `index` over what the frames before it left, as the codec says it depends on them:
// over the frame decoded last when that is one it may be drawn over, and otherwise over the frames
// it needs, which the codec decodes first.
bool Shown::decodeFrame(int index) {
  SkCodec::FrameInfo frame;
  if (!codec_->getFrameInfo(index, &frame)) {
    return false;
  }
  SkCodec::Options options;
  options.fFrameIndex = index;
  options.fPriorFrame = SkCodec::kNoFrame;
  if (frame.fRequiredFrame != SkCodec::kNoFrame && composedFrame_ >= frame.fRequiredFrame &&
      composedFrame_ < index) {
    SkCodec::FrameInfo shown;
    if (codec_->getFrameInfo(composedFrame_, &shown) &&
        shown.fDisposalMethod != SkCodecAnimation::DisposalMethod::kRestorePrevious) {
      options.fPriorFrame = composedFrame_;
    }
  }
  if (frame.fRequiredFrame == SkCodec::kNoFrame) {
    composed_.eraseColor(SK_ColorTRANSPARENT);
  }
  composedFrame_ = -1;
  if (!decodedWell(codec_->getPixels(composed_.pixmap(), &options))) {
    return false;
  }
  composedFrame_ = index;
  return true;
}

// Draws what was decoded into new pages, turned upright and made smaller, smoothed through mipmaps
// where it shrinks much.
bool Shown::giveComposed(Pages &pages) {
  if (!pages.make(given_.computeMinByteSize())) {
    return false;
  }
  auto surface =
      SkSurfaces::WrapPixels(given_, reinterpret_cast<void *>(pages.address), given_.minRowBytes());
  if (!surface) {
    return false;
  }
  auto *canvas = surface->getCanvas();
  canvas->clear(SK_ColorTRANSPARENT);
  canvas->concat(SkEncodedOriginToMatrix(origin_, given_.width(), given_.height()));
  SkPaint copy;
  copy.setBlendMode(SkBlendMode::kSrc);
  // Drawn from a copy the drawing may keep, since the next frame decodes over these pixels.
  auto image = SkImages::RasterFromBitmap(composed_);
  canvas->drawImageRect(image, SkRect::Make(stored_),
                        SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &copy);
  return true;
}

::PreviewStatus Shown::nextFrame(::Preview::NextFrameResults::Builder answer, Pages &pages) {
  if (frames_ <= 1 || next_ < 0) {
    return ::PreviewStatus::FAILED;
  }
  SkCodec::FrameInfo frame;
  if (!codec_->getFrameInfo(next_, &frame) || !decodeFrame(next_) || !giveComposed(pages)) {
    return ::PreviewStatus::FAILED;
  }
  setPixels(answer.initPixels(), given_, primaries_);
  answer.setDuration(durationOf(frame));
  if (++next_ == frames_) {
    // The frames have all been shown once more; they start again while the animation repeats.
    ++played_;
    next_ = (repetitions_ < 0 || played_ <= repetitions_) ? 0 : -1;
  }
  answer.setLast(next_ < 0);
  return ::PreviewStatus::DECODED;
}

// Gives what `pages` holds to the program, to read only.
void give(base::rpc::Carried<base::Pageset> &contents, Pages &pages) {
  contents = pages.pageset.duplicate(PagesetRights::kTransfer | PagesetRights::kObserve |
                                     PagesetRights::kRead);
}

class Service : public rpc::Preview::Service {
public:
  base::rpc::Handled open(OpenContext context) override {
    auto request = context.params();
    auto width = std::min(request.getWidth(), kLargestSide);
    auto height = std::min(request.getHeight(), kLargestSide);
    auto answer = context.results();
    Pages pages;
    auto status = ::PreviewStatus::FAILED;
    if (opened_) {
      context.fail(SystemCallError::kAlready);
      co_return;
    }
    opened_ = true;
    if (width != 0 && height != 0) {
      auto scale = request.getScale();
      Asked asked{width, height, std::isfinite(scale) ? std::clamp(scale, 0.25f, 8.0f) : 1.0f,
                  request.getFill(), request.getPage()};
      // Primaries that could be no display's are taken as sRGB's, as none at all are.
      if (request.hasPrimaries()) {
        auto named = request.getPrimaries();
        display::color::Primaries primaries{{named.getRedX(), named.getRedY()},
                                            {named.getGreenX(), named.getGreenY()},
                                            {named.getBlueX(), named.getBlueY()},
                                            {named.getWhiteX(), named.getWhiteY()}};
        if (display::color::plausible(primaries)) {
          asked.primaries = primaries;
        }
      }
      status = shown_.open(request.getPath().cStr(), asked, answer, pages);
    }
    answer.setStatus(status);
    if (status == ::PreviewStatus::DECODED && pages.pageset.valid()) {
      give(context.handles.contents, pages);
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled nextFrame(NextFrameContext context) override {
    auto answer = context.results();
    Pages pages;
    // A film's pictures go only to the surface it is presented on.
    auto status = shown_.nextFrame(answer, pages);
    answer.setStatus(status);
    if (status == ::PreviewStatus::DECODED) {
      give(context.handles.contents, pages);
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled page(PageContext context) override {
    auto answer = context.results();
    Pages pages;
    auto status = shown_.page(context.params().getIndex(), answer, pages);
    answer.setStatus(status);
    if (status == ::PreviewStatus::DECODED) {
      give(context.handles.contents, pages);
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled play(PlayContext context) override {
    auto *player = shown_.player_.get();
    auto played =
        shown_.movie_ ? co_await shown_.movie_->play() : player && co_await player->play();
    context.results().setPlayed(played);
    context.reply();
  }

  base::rpc::Handled pause(PauseContext context) override {
    if (shown_.movie_) {
      shown_.movie_->pause();
    } else if (shown_.player_) {
      shown_.player_->pause();
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled seek(SeekContext context) override {
    if (shown_.movie_) {
      shown_.movie_->seek(context.params().getPosition());
    } else if (shown_.player_) {
      shown_.player_->seek(context.params().getPosition());
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled volume(VolumeContext context) override {
    auto percent = context.params().getPercent();
    if (shown_.movie_) {
      (void)co_await shown_.movie_->volume(percent);
    } else if (shown_.player_) {
      (void)co_await shown_.player_->volume(percent);
    }
    context.reply();
  }

  base::rpc::Handled playback(PlaybackContext context) override {
    auto since = context.params().getSince();
    if (shown_.movie_) {
      shown_.movie_->wait(std::move(context), since);
      co_return;
    }
    if (!shown_.player_) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    shown_.player_->wait(std::move(context), since);
    co_return;
  }

  base::rpc::Handled present(PresentContext context) override {
    auto surface = context.paramHandles.surface.take();
    auto presenting =
        shown_.movie_ && surface.valid() && co_await shown_.movie_->present(std::move(surface));
    context.results().setPresenting(presenting);
    context.reply();
  }

  explicit Service(base::Executor &executor) : shown_(executor) {}

  // Stops what plays, as the helper ends.
  void stop() {
    if (shown_.movie_) {
      shown_.movie_->stop();
    }
    if (shown_.player_) {
      shown_.player_->stop();
    }
  }

private:
  Shown shown_;
  bool opened_ = false;
};

int run() {
  base::Channel channel(
      ChannelHandle(static_cast<uint64_t>(base::takeStartupHandle(kPreviewStartupHandle))));
  if (!channel.valid()) {
    std::fprintf(stderr, "Previewer is started by a program showing a preview.\n");
    return 2;
  }
  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  Service service(executor);
  rpc::Preview::Server server(executor, std::move(channel), service);
  // The program closing its end, as it does when the preview moves on, ends this, and what plays.
  struct Ending {
    base::Executor &executor;
    Service &service;
  } ending{executor, service};
  server.onEnded(
      [](void *state) {
        auto *ending = static_cast<Ending *>(state);
        ending->service.stop();
        ending->executor.stop();
      },
      &ending);
  server.start();
  executor.run();
  executor.drain();
  return 0;
}
} // namespace
} // namespace desktop::ui::files::previewer

int main(int, char *[], char *[]) {
  try {
    return desktop::ui::files::previewer::run();
  } catch (const std::exception &) {
    return 1;
  }
}
