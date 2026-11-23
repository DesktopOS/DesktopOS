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
#include <algorithm>
#include <base/async.h>
#include <base/clock.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <display/color.h>
#include <exception>
#include <functional>
#include <media/media.h>
#include <memory>
#include <mutex>
#include <optional>
#include <preview.capnp.h>
#include <preview.rpc.h>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>
#include <window/window.h>

namespace desktop::base::rpc {
class Client;
}

// Previewer shows what one file holds for a preview; see main.cpp and library/ui/files.md#previews.
namespace desktop::ui::files::previewer {

// A file larger than this is not read, and a picture with more pixels than this is not decoded:
// 256 MiB of them at four bytes each.
inline constexpr uint64_t kLargestFile = 128ull << 20;
inline constexpr uint64_t kLargestPixels = 64ull << 20;

// The largest size a program may ask for, across or down.
inline constexpr uint32_t kLargestSide = 16384;

// What open() was asked for: the most pixels across and down, how many pixels the preview shows to
// a logical unit, whether what has no size in pixels of its own is drawn as large as fits rather
// than at its own size at that scale, and the page of a document drawn first.
struct Asked {
  uint32_t width = 0, height = 0;
  float scale = 1;
  bool fill = false;
  uint32_t page = 0;
  // The primaries a picture's pixels are given in, with sRGB's curve.
  display::color::Primaries primaries = display::color::kSrgb;

  // How many pixels to a unit something `across` by `down` units is drawn at, `perUnit` being as
  // many as its own size is: as large as fits the size asked for with `fill`, and otherwise its
  // own size, or smaller to fit.
  float drawn(float across, float down, float perUnit) const {
    auto fits = std::min(static_cast<float>(width) / across, static_cast<float>(height) / down);
    return fill ? fits : std::min(perUnit, fits);
  }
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

// Says the pixels are laid out as `given`, in the space `primaries` and sRGB's curve make.
inline void setPixels(::PreviewPixels::Builder into, const SkImageInfo &given,
                      const display::color::Primaries &primaries = display::color::kSrgb) {
  into.setWidth(static_cast<uint32_t>(given.width()));
  into.setHeight(static_cast<uint32_t>(given.height()));
  into.setRowBytes(static_cast<uint32_t>(given.minRowBytes()));
  if (primaries != display::color::kSrgb) {
    auto named = into.initPrimaries();
    named.setRedX(static_cast<float>(primaries.red.x));
    named.setRedY(static_cast<float>(primaries.red.y));
    named.setGreenX(static_cast<float>(primaries.green.x));
    named.setGreenY(static_cast<float>(primaries.green.y));
    named.setBlueX(static_cast<float>(primaries.blue.x));
    named.setBlueY(static_cast<float>(primaries.blue.y));
    named.setWhiteX(static_cast<float>(primaries.white.x));
    named.setWhiteY(static_cast<float>(primaries.white.y));
  }
}

// Whether `contents` begin as a font file the system reads does: TrueType or OpenType, or a
// collection of them.
bool isFont(const SkData &contents);

// Draws a specimen of the font `contents` hold, its first face for a collection, into pages,
// saying what it is in `answer`; see font.cpp.
::PreviewStatus showFont(sk_sp<SkData> contents, const Asked &asked,
                         ::Preview::OpenResults::Builder answer, Pages &pages);
// Whether `contents` begin as an SVG picture, and draws one into pages as a picture at its own size
// at the scale asked for, or smaller to fit, or as large as fits when asked to fill, saying what it
// is in `answer`; see svg.cpp.
bool isSvg(const SkData &contents);
::PreviewStatus showSvg(sk_sp<SkData> contents, const Asked &asked,
                        ::Preview::OpenResults::Builder answer, Pages &pages);

// For a document kept as a Zip archive of its parts (Office Open XML, OpenDocument, EPUB, iWork) or
// a comic book kept as a Zip archive of its pages, says what it is in `answer` and gives the
// picture it carries to `decode`, answering what that does; or UNKNOWN for one carrying none, with
// its format said, and for anything else, with nothing said. See thumbnail.cpp.
::PreviewStatus showCarried(const SkData &contents, ::Preview::OpenResults::Builder answer,
                            const std::function<::PreviewStatus(sk_sp<SkData>)> &decode);

// Lists the entries of the archive `contents` hold into pages, saying what it is in `answer`, or
// answers UNKNOWN for anything that is not an archive; see archive.cpp.
::PreviewStatus showArchive(const SkData &contents, ::Preview::OpenResults::Builder answer,
                            Pages &pages);

// Whether `contents` hold a PDF document.
bool isDocument(const SkData &contents);

// A PDF document, which PDFium draws a page at a time; see pdf.cpp.
class Document {
public:
  Document() = default;
  ~Document();
  Document(const Document &) = delete;
  Document &operator=(const Document &) = delete;

  // Opens the document `contents` hold and draws the page asked for, or its last, into pages,
  // saying what it is in `answer`.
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
// What a recording's tags say of it, and the picture it carries, encoded as the file holds it.
struct Tags {
  std::string title, artist, album;
  std::vector<uint8_t> picture;
};

// A recording's samples, decoded from the file's contents, which it reads from while it lasts:
// interleaved 16-bit samples, one or two channels, the first two of a recording with more.
class Decoder {
public:
  virtual ~Decoder() = default;

  // Up to `count` frames into `into`, which has room for that many; 0 at the end.
  virtual size_t read(int16_t *into, size_t count) = 0;
  virtual bool seek(uint64_t frame) = 0;

  uint32_t rate = 0, channels = 0;
  uint64_t frames = 0; // How many it has, or 0 when it does not say.
  const char *format = "";
};

// A decoder for the recording `contents` hold, reading its tags into `tags`, or null for one in no
// format the helper plays: WAV or AIFF, FLAC, MP3, Ogg Vorbis or Ogg Opus. See sound.cpp.
std::unique_ptr<Decoder> openSound(const SkData &contents, Tags &tags);

// The picture a recording carries, drawn upright into pages at most 200 logical units on its longer
// side at the scale asked for, or false when it does not decode.
bool drawCover(const std::vector<uint8_t> &picture, const Asked &asked, SkImageInfo &given,
               Pages &pages);

// Plays a recording through the audio service, which it connects to when first asked to play, and
// says where it has got to. Belongs to the executor's thread.
class Player {
public:
  Player(base::Executor &executor, std::unique_ptr<Decoder> decoder);
  ~Player();
  Player(const Player &) = delete;
  Player &operator=(const Player &) = delete;

  // Plays from where it is, or from the start once it has ended; false when there is no audio
  // output to play on.
  base::Async<bool> play();
  void pause();
  void seek(uint64_t milliseconds);

  // Plays `percent` of the way up the volume's decibel scale from now on (audio/volume.h), which
  // is how loud it plays once it connects to the audio service if it has not yet.
  base::Async<bool> volume(float percent);

  // Stops playing for good, as the helper ends: the pump ends once its calls to the audio service,
  // which this fails, have returned.
  void stop();

  // Answers `context` with where playing has got to once that has changed since `since`, the
  // generation of an earlier answer.
  void wait(rpc::Preview::PlaybackContext context, uint64_t since);

  uint64_t milliseconds(uint64_t frames) const;
  const Decoder &decoder() const { return *decoder_; }

  // Where playing has got to, in microseconds: the frames the audio service has taken, and the
  // time since it last took a buffer while it plays, which a film's pictures are timed by. Nothing
  // while it is not playing, or a seek waits for what was queued before it.
  std::optional<int64_t> position() const;
  bool ended() const { return ended_; }

private:
  base::Async<bool> connect();
  base::Task pump();
  void changed();
  void answer(rpc::Preview::PlaybackContext &context);

  base::Executor &executor_;
  std::unique_ptr<Decoder> decoder_;
  std::unique_ptr<base::rpc::Client> transport_;
  base::Pageset pool_;
  base::Vmar mapping_;
  uint8_t *poolBytes_ = nullptr;
  size_t poolSize_ = 0;
  uint32_t maxFrames_ = 0, depth_ = 0;
  // The Q16 gain it plays at.
  uint32_t gain_ = 65536;

  bool playing_ = false, ended_ = false, pumping_ = false, stopping_ = false;
  // Frames the audio service has taken, and as of the last report; and a seek the pump is to make
  // once what it queued has played.
  uint64_t played_ = 0, shown_ = 0;
  std::optional<uint64_t> seeking_;
  // When the audio service last took a buffer.
  base::Deadline taken_{};

  uint64_t generation_ = 1;
  std::vector<rpc::Preview::PlaybackContext> waiting_;
};

// A recording kept in a container the media engine reads, its sound `track`, for the Player; or
// null for one the engine does not decode. It reads through `container`. See movie.cpp.
std::unique_ptr<Decoder> openContainerSound(std::shared_ptr<media::Container> container,
                                            size_t track);

// A film: its pictures decoded on a thread of its own, a few ahead, and drawn for the surface it is
// presented on, which each is committed to as the clock reaches it; its sound played by a Player,
// whose position is the clock while it plays, and the system's otherwise. Belongs to the executor's
// thread. See movie.cpp.
class Movie {
public:
  Movie(base::Executor &executor, std::shared_ptr<media::Container> container, size_t track,
        std::unique_ptr<media::VideoDecoder> decoder, std::unique_ptr<Player> sound);
  ~Movie();
  Movie(const Movie &) = delete;
  Movie &operator=(const Movie &) = delete;

  // Decodes the first picture, upright and no larger than asked, into pages, saying what it is in
  // `answer`, and starts decoding the rest.
  ::PreviewStatus open(const Asked &asked, ::Preview::OpenResults::Builder answer, Pages &pages);
  void setPixels(::PreviewPixels::Builder into) const;

  // Shows the pictures from now on on a surface embedded in the program's window, through its
  // channel, in place of any surface before; false where it cannot. See Preview.present.
  base::Async<bool> present(base::Channel surface);

  // Plays from where it is, or from the start once it has ended, with sound where there is an
  // output to play it on, and silently otherwise; pauses; goes to `milliseconds` into it.
  base::Async<bool> play();
  void pause();
  void seek(uint64_t milliseconds);
  void stop();

  // How loud its sound plays, as Player::volume; nothing for a film with no sound.
  base::Async<bool> volume(float percent);

  // As Player::wait.
  void wait(rpc::Preview::PlaybackContext context, uint64_t since);

  // How long it lasts, in milliseconds.
  uint64_t length() const;

private:
  // Memory a picture is drawn into for the surface, reused from one picture to the next.
  struct Pixels {
    std::unique_ptr<uint32_t[]> data;
    size_t size = 0;
  };

  struct Shown {
    // For the surface, `width` by `height`: drawn into pixels, or, for a 4:2:0 picture shown as it
    // is stored, its samples, `samples` saying how they become colors, a plane of luma and then one
    // of chroma, each row as narrow as it can be (window::Planes); or for one decoded on the GPU,
    // its samples where they were decoded, `shared`, with no pixels.
    Pixels pixels;
    uint32_t width = 0, height = 0;
    std::optional<window::Samples> samples;
    std::shared_ptr<const media::SharedSamples> shared;
    media::Time pts = 0;
    // Given at once, whatever the clock says: what a seek goes to.
    bool now = false;
  };

  // The next picture, once it is due, or at once after a seek; FAILED once stopped.
  base::Async<::PreviewStatus> take(Shown &shown);
  // Keeps a picture's memory for the next, and lets go of samples it shared; called under `lock_`.
  void recycle(Shown &shown);
  // Commits each picture to `surface` as take() gives it, and follows its size, while it is the
  // one shown on.
  base::Task presenting(std::shared_ptr<window::Window> surface);
  // A commit to `surface` was answered, so it shows a picture, if it is still the one shown on.
  void shownOn(const window::Window &surface);
  base::Task following(std::shared_ptr<window::Window> surface);
  // The size pictures decoded on the GPU are drawn at for the surface: its area's, or the film's
  // where that is smaller, keeping its proportions.
  void retarget();

  void decode();
  void openHardware();
  base::Task watch();
  media::Time clock();
  void anchor(media::Time time);
  // Tells the decoding thread where the clock is anchored and whether it runs (`paced_`).
  void publish();
  void changed();
  void answer(rpc::Preview::PlaybackContext &context);

  base::Executor &executor_;
  std::shared_ptr<media::Container> container_;
  size_t track_;
  std::unique_ptr<media::Cursor> cursor_;
  std::unique_ptr<media::VideoDecoder> decoder_;
  std::unique_ptr<Player> sound_;
  SkImageInfo given_;
  // The film's size upright, and the surface its pictures are shown on, if any.
  uint32_t filmWidth_ = 0, filmHeight_ = 0;
  std::shared_ptr<window::Window> surface_;
  // Whether a picture has been shown on it: a commit to it was answered.
  bool showing_ = false;
  int rotation_ = 0;
  media::Time length_ = 0;

  // Shared with the decoding thread, under the lock: the pictures decoded and not yet given, a
  // seek it is to make, whether it has reached the end, and whether it is to stop.
  std::mutex lock_;
  std::condition_variable room_;
  std::deque<Shown> shown_;
  std::optional<media::Time> seeking_;
  uint64_t seeks_ = 0;
  bool decoded_ = false, stopping_ = false;
  // Whether pictures decoded on the GPU go to the surface where they were decoded, which stops
  // once the surface cannot take them so; and whether a picture shared was let go since the
  // decoding thread last looked, which a decoder whose pictures are all held waits for.
  bool sharing_ = true, letGo_ = false;
  // A decoder on the GPU, opened as the film first plays, for the decoding thread to change to.
  std::unique_ptr<media::VideoDecoder> arriving_;
  // The size pictures decoded on the GPU are drawn at for the surface, zero for the first's until
  // it has one, and memory to draw pictures into.
  uint32_t targetWidth_ = 0, targetHeight_ = 0;
  std::vector<Pixels> spare_;
  // Set by either thread to wake take(): a picture came, or playing changed.
  base::Timer wake_ = base::Timer::create();
  std::thread decoding_;
  std::thread opening_;

  // The decoding thread's: the software decoder while a GPU's has yet to draw a picture, which it
  // goes back to if that fails first, and the time of the last picture it gave.
  std::unique_ptr<media::VideoDecoder> software_;
  media::Time produced_ = 0;

  // The clock, on the executor's thread: playing or not, the time it is anchored at and when, and
  // whether the sound plays and has caught up with the last seek.
  bool playing_ = false, ended_ = false, sounding_ = false, watching_ = false, opened_ = false;
  base::Timer tick_ = base::Timer::create();
  media::Time anchored_ = 0, last_ = 0;
  base::Deadline since_{};
  std::optional<media::Time> soundSeek_;
  media::Time reported_ = 0;

  uint64_t generation_ = 1;
  std::vector<rpc::Preview::PlaybackContext> waiting_;

  // The clock as the decoding thread reads it, to leave undrawn the pictures it has already passed:
  // whether it runs, and the time it was anchored at and when. Under a lock of its own, since the
  // executor's thread anchors it while holding `lock_`.
  struct Paced {
    bool playing = false;
    media::Time anchored = 0;
    base::Deadline since{};
  };
  std::mutex pacedLock_;
  Paced paced_;
};
} // namespace desktop::ui::files::previewer
