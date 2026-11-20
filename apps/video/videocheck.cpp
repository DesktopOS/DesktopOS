/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   videocheck
 *   Desktop Video Utilities
 **********************************************************/
#include <base/process.h>
#include <chrono>
#include <cmath>
#include <media/media.h>
#include <stdio.h>
#include <vector>

// Checks the media engine's decoding on the GPU against its decoding on the processor: decodes each
// file's first picture track both ways, draws every picture at its own size, and reports how far
// apart the two are, as PSNR over red, green and blue, and how long each took. The GPU's pictures
// are converted to RGB by VA-API's post-processing and the processor's by media::draw, so even a
// decode identical in its samples differs a little.
//
// Exits 0 when every file's pictures all agree to within kLeast, 2 when there is no decoder on the
// GPU for a file, as on a machine without a GPU a VA-API driver serves, and 1 otherwise.
namespace {
using namespace desktop;

constexpr int kNoDecoder = 2;

// The PSNR, in decibels, below which two drawings of a picture are taken to differ.
constexpr double kLeast = 35;

// A track's pictures, in presentation order, from a decoder fed by its own cursor.
class Pictures {
public:
  Pictures(media::Container &container, size_t track, std::unique_ptr<media::VideoDecoder> decoder)
      : cursor_(container.cursor(track)), decoder_(std::move(decoder)) {}

  // The next picture, or false at the end; `failed` counts packets the decoder refused.
  bool next(media::Picture &picture) {
    for (;;) {
      if (decoder_->receive(picture)) {
        return true;
      }
      if (drained_) {
        return false;
      }
      media::Packet packet;
      if (cursor_->next(packet)) {
        failed += decoder_->send(packet) ? 0 : 1;
      } else {
        decoder_->drain();
        drained_ = true;
      }
    }
  }

  int failed = 0;

private:
  std::unique_ptr<media::Cursor> cursor_;
  std::unique_ptr<media::VideoDecoder> decoder_;
  bool drained_ = false;
};

double psnr(const std::vector<uint32_t> &one, const std::vector<uint32_t> &other) {
  double squares = 0;
  for (size_t index = 0; index < one.size(); ++index) {
    for (int shift = 0; shift < 24; shift += 8) {
      auto difference = static_cast<int>((one[index] >> shift) & 0xff) -
                        static_cast<int>((other[index] >> shift) & 0xff);
      squares += difference * difference;
    }
  }
  if (squares == 0) {
    return INFINITY;
  }
  return 10 * std::log10(255.0 * 255.0 * 3 * static_cast<double>(one.size()) / squares);
}

int check(const char *path) {
  auto source = media::openFile(path);
  auto container = source ? media::open(source) : nullptr;
  if (!container) {
    fprintf(stderr, "videocheck: %s is not a container the media engine reads\n", path);
    return 1;
  }
  size_t track = 0;
  while (track < container->tracks.size() && !container->tracks[track].video) {
    ++track;
  }
  if (track == container->tracks.size()) {
    fprintf(stderr, "videocheck: %s has no pictures\n", path);
    return 1;
  }
  const auto &about = container->tracks[track];
  auto hardware = media::openHardwareVideo(about);
  if (!hardware) {
    printf("%s: %s, %ux%u: no decoder on the GPU.\n", path, media::nameOf(about.codec), about.width,
           about.height);
    return kNoDecoder;
  }
  auto software = media::openVideo(about, 4);
  if (!software) {
    fprintf(stderr, "videocheck: %s: no software decoder for %s\n", path,
            media::nameOf(about.codec));
    return 1;
  }
  Pictures gpu(*container, track, std::move(hardware));
  Pictures processor(*container, track, std::move(software));

  using Clock = std::chrono::steady_clock;
  Clock::duration gpuTime{}, processorTime{};
  // Draws the next picture of `pictures` at its own size into `into`, timing it; false at the end.
  auto take = [](Pictures &pictures, std::vector<uint32_t> &into, media::Picture &picture,
                 Clock::duration &spent, bool &drawn) {
    auto start = Clock::now();
    if (!pictures.next(picture)) {
      return false;
    }
    into.assign(static_cast<size_t>(picture.width) * picture.height, 0);
    drawn = media::draw(picture, 0, into.data(), picture.width, picture.height, picture.width * 4);
    spent += Clock::now() - start;
    return true;
  };

  size_t compared = 0, differing = 0, undrawn = 0, misplaced = 0;
  double least = INFINITY, sum = 0;
  std::vector<uint32_t> fromGpu, fromProcessor;
  for (;;) {
    media::Picture one, other;
    bool gpuDrawn = false, processorDrawn = false;
    auto hasOne = take(gpu, fromGpu, one, gpuTime, gpuDrawn);
    auto hasOther = take(processor, fromProcessor, other, processorTime, processorDrawn);
    if (!hasOne || !hasOther) {
      if (hasOne != hasOther) {
        printf("%s: the %s decode gave more pictures.\n", path, hasOne ? "GPU's" : "processor's");
        ++misplaced;
      }
      break;
    }
    if (!gpuDrawn) {
      ++undrawn;
      continue;
    }
    if (one.pts != other.pts || one.width != other.width || one.height != other.height) {
      printf("%s: picture %zu: the GPU gave %ux%u at %lld us, the processor %ux%u at %lld us.\n",
             path, compared, one.width, one.height, static_cast<long long>(one.pts), other.width,
             other.height, static_cast<long long>(other.pts));
      ++misplaced;
      break;
    }
    auto measured = psnr(fromGpu, fromProcessor);
    if (measured < kLeast) {
      ++differing;
      printf("%s: picture %zu at %lld us differs: %.1f dB.\n", path, compared,
             static_cast<long long>(one.pts), measured);
    }
    least = std::min(least, measured);
    sum += std::isinf(measured) ? 99 : measured;
    ++compared;
  }

  auto milliseconds = [](Clock::duration spent) {
    return std::chrono::duration<double, std::milli>(spent).count();
  };
  printf("%s: %s, %ux%u: %zu pictures compared, %.1f dB on average, %.1f dB at worst; GPU %.1f ms, "
         "processor %.1f ms a picture, with drawing.\n",
         path, media::nameOf(about.codec), about.width, about.height, compared,
         compared ? sum / static_cast<double>(compared) : 0.0, compared ? least : 0.0,
         compared ? milliseconds(gpuTime) / static_cast<double>(compared) : 0.0,
         compared ? milliseconds(processorTime) / static_cast<double>(compared) : 0.0);
  if (gpu.failed || processor.failed || undrawn) {
    printf("%s: packets refused: GPU %d, processor %d; GPU pictures not drawn: %zu.\n", path,
           gpu.failed, processor.failed, undrawn);
  }
  return compared && !differing && !misplaced && !undrawn && !gpu.failed ? 0 : 1;
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  if (argc < 2) {
    fprintf(stderr, "usage: videocheck FILE...\n");
    return 1;
  }
  auto result = 0;
  for (int index = 1; index < argc; ++index) {
    auto checked = check(argv[index]);
    if (checked == 1 || result == 0) {
      result = checked;
    }
  }
  return result;
}
