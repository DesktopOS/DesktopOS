/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A media extension the test suite's previews play through
 *   Desktop Applications
 **********************************************************/
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <media/extension.h>
#include <vector>

// A media extension built against the SDK as a port's is: it reads the AVI files the suite's
// previews write (apps/testsuite/previews.cpp), whose pictures are uncompressed I420 and whose
// sound is mono IMA ADPCM, and decodes both, neither of which the system decodes itself. A picture
// whose first sample is 0xee ends it at once, as an extension failing in the middle of a film
// would.
namespace {

using namespace desktop::media;

constexpr uint8_t kEnding = 0xee;

uint32_t le32(const uint8_t *bytes) {
  return static_cast<uint32_t>(bytes[0]) | static_cast<uint32_t>(bytes[1]) << 8 |
         static_cast<uint32_t>(bytes[2]) << 16 | static_cast<uint32_t>(bytes[3]) << 24;
}

uint16_t le16(const uint8_t *bytes) { return static_cast<uint16_t>(bytes[0] | bytes[1] << 8); }

bool named(const uint8_t *bytes, const char *name) { return std::memcmp(bytes, name, 4) == 0; }

// A stream's chunks in the movie list, and when each is presented.
struct Stream {
  Track track;
  std::vector<uint64_t> offsets;
  std::vector<uint32_t> sizes;
  std::vector<Time> times;
  // A picture's time, or a second's bytes of sound.
  Time each = 0;
  uint32_t bytesASecond = 0;
};

class Avi;

class AviCursor : public Cursor {
public:
  AviCursor(const Avi &avi, const Stream &stream) : avi_(avi), stream_(stream) {}
  bool next(Packet &packet) override;
  Time seek(Time time) override {
    auto later = std::upper_bound(stream_.times.begin(), stream_.times.end(), time);
    at_ =
        later == stream_.times.begin() ? 0 : static_cast<size_t>(later - stream_.times.begin()) - 1;
    return stream_.times.empty() ? 0 : stream_.times[at_];
  }

private:
  const Avi &avi_;
  const Stream &stream_;
  size_t at_ = 0;
};

class Avi : public Container {
public:
  explicit Avi(std::shared_ptr<Source> source) : source_(std::move(source)) {}

  bool parse() {
    uint8_t head[12];
    if (!source_->read(0, head, sizeof(head)) || !named(head, "RIFF") || !named(head + 8, "AVI ")) {
      return false;
    }
    walk(12, source_->length());
    for (auto &stream : streams_) {
      tracks.push_back(stream.track);
    }
    format = "AVI";
    for (const auto &stream : streams_) {
      if (!stream.times.empty()) {
        duration = std::max(duration, stream.times.back() + (stream.track.video ? stream.each : 0));
      }
    }
    return !streams_.empty();
  }

  std::unique_ptr<Cursor> cursor(size_t track) override {
    return track < streams_.size() ? std::make_unique<AviCursor>(*this, streams_[track]) : nullptr;
  }

  bool read(uint64_t offset, std::vector<uint8_t> &into, uint32_t size) const {
    into.resize(size);
    return source_->read(offset, into.data(), size);
  }

private:
  // The chunks from `at` to `end`, into the lists the header and the movie are.
  void walk(uint64_t at, uint64_t end) {
    while (at + 8 <= end) {
      uint8_t header[12];
      if (!source_->read(at, header, std::min<uint64_t>(12, end - at))) {
        return;
      }
      auto size = le32(header + 4);
      if (named(header, "LIST")) {
        walk(at + 12, std::min<uint64_t>(at + 8 + size, end));
      } else if (named(header, "strh") || named(header, "strf")) {
        std::vector<uint8_t> body;
        if (size > 4096 || !read(at + 8, body, size)) {
          return;
        }
        describe(header, body);
      } else if (header[2] == 'd' || header[2] == 'w') {
        auto index = static_cast<size_t>((header[0] - '0') * 10 + (header[1] - '0'));
        if (index < streams_.size()) {
          add(streams_[index], at + 8, size);
        }
      }
      at += 8 + size + (size & 1);
    }
  }

  void describe(const uint8_t *header, const std::vector<uint8_t> &body) {
    if (named(header, "strh") && body.size() >= 32) {
      streams_.emplace_back();
      auto &stream = streams_.back();
      stream.track.video = named(body.data(), "vids");
      auto scale = le32(body.data() + 20), rate = le32(body.data() + 24);
      stream.each = rate ? static_cast<Time>(scale) * 1000000 / rate : 0;
      return;
    }
    if (streams_.empty()) {
      return;
    }
    auto &stream = streams_.back();
    auto &track = stream.track;
    if (track.video && body.size() >= 40) {
      track.codec = Codec::kRawVideo;
      track.width = le32(body.data() + 4);
      track.height = le32(body.data() + 8);
      track.bits = le16(body.data() + 14);
      auto fourcc = body.data() + 16;
      track.tag = static_cast<uint32_t>(fourcc[0]) << 24 | static_cast<uint32_t>(fourcc[1]) << 16 |
                  static_cast<uint32_t>(fourcc[2]) << 8 | fourcc[3];
    } else if (!track.video && body.size() >= 16 && le16(body.data()) == 0x11) {
      track.codec = Codec::kAdpcmIma;
      track.channels = le16(body.data() + 2);
      track.rate = le32(body.data() + 4);
      stream.bytesASecond = le32(body.data() + 8);
      track.blockAlign = le16(body.data() + 12);
      track.bits = le16(body.data() + 14);
    }
  }

  void add(Stream &stream, uint64_t offset, uint32_t size) {
    Time time = 0;
    if (stream.track.video) {
      time = static_cast<Time>(stream.times.size()) * stream.each;
    } else if (stream.bytesASecond) {
      uint64_t before = 0;
      for (auto each : stream.sizes) {
        before += each;
      }
      time = static_cast<Time>(before * 1000000 / stream.bytesASecond);
    }
    stream.offsets.push_back(offset);
    stream.sizes.push_back(size);
    stream.times.push_back(time);
  }

  std::shared_ptr<Source> source_;
  std::vector<Stream> streams_;
};

bool AviCursor::next(Packet &packet) {
  if (at_ >= stream_.offsets.size() ||
      !avi_.read(stream_.offsets[at_], packet.data, stream_.sizes[at_])) {
    return false;
  }
  packet.pts = stream_.times[at_];
  packet.duration = stream_.track.video ? stream_.each : 0;
  packet.key = true;
  ++at_;
  return true;
}

// I420 pictures: the luma, then each chroma plane at half the width and height.
class Pictures : public VideoDecoder {
public:
  explicit Pictures(const Track &track) : width_(track.width), height_(track.height) {}

  bool send(const Packet &packet) override {
    auto chroma = static_cast<size_t>((width_ + 1) / 2) * ((height_ + 1) / 2);
    if (packet.data.size() < static_cast<size_t>(width_) * height_ + 2 * chroma) {
      return false;
    }
    if (packet.data[0] == kEnding) {
      std::_Exit(3);
    }
    held_ = packet.data;
    pts_ = packet.pts;
    waiting_ = true;
    return true;
  }

  bool receive(Picture &picture) override {
    if (!waiting_) {
      return false;
    }
    waiting_ = false;
    picture = Picture{};
    picture.pts = pts_;
    picture.width = width_;
    picture.height = height_;
    picture.chroma = Picture::Chroma::kHalf420;
    picture.color.matrix = 6;
    auto chromaWidth = (width_ + 1) / 2;
    auto luma = static_cast<size_t>(width_) * height_;
    auto chroma = static_cast<size_t>(chromaWidth) * ((height_ + 1) / 2);
    picture.planes[0] = held_.data();
    picture.planes[1] = held_.data() + luma;
    picture.planes[2] = held_.data() + luma + chroma;
    picture.strides[0] = width_;
    picture.strides[1] = picture.strides[2] = chromaWidth;
    return true;
  }

  void drain() override {}
  void reset() override { waiting_ = false; }

private:
  uint32_t width_, height_;
  std::vector<uint8_t> held_;
  Time pts_ = 0;
  bool waiting_ = false;
};

// Mono IMA ADPCM as WAVE keeps it: blocks of `blockAlign` bytes, each a header of its first sample
// and the step's index, then two samples a byte, the low four bits first.
class Samples : public AudioDecoder {
public:
  explicit Samples(const Track &track) : block_(track.blockAlign) {
    rate = track.rate;
    channels = 1;
  }

  bool decode(const Packet &packet, std::vector<int16_t> &into) override {
    static constexpr int kSteps[] = {
        7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,   21,    23,
        25,    28,    31,    34,    37,    41,    45,    50,    55,    60,    66,   73,    80,
        88,    97,    107,   118,   130,   143,   157,   173,   190,   209,   230,  253,   279,
        307,   337,   371,   408,   449,   494,   544,   598,   658,   724,   796,  876,   963,
        1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,  2272,  2499,  2749, 3024,  3327,
        3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,  9493, 10442, 11487,
        12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
    static constexpr int kIndices[] = {-1, -1, -1, -1, 2, 4, 6, 8};
    const auto *data = packet.data.data();
    for (size_t start = 0; start + 4 <= packet.data.size(); start += block_) {
      auto end = std::min<size_t>(start + block_, packet.data.size());
      int predictor = static_cast<int16_t>(le16(data + start));
      int index = std::min<int>(data[start + 2], 88);
      into.push_back(static_cast<int16_t>(predictor));
      for (auto at = start + 4; at < end; ++at) {
        for (int nibble : {data[at] & 0xf, data[at] >> 4}) {
          auto step = kSteps[index];
          auto difference = step >> 3;
          difference += (nibble & 1) ? step >> 2 : 0;
          difference += (nibble & 2) ? step >> 1 : 0;
          difference += (nibble & 4) ? step : 0;
          predictor =
              std::clamp(predictor + ((nibble & 8) ? -difference : difference), -32768, 32767);
          index = std::clamp(index + kIndices[nibble & 7], 0, 88);
          into.push_back(static_cast<int16_t>(predictor));
        }
      }
    }
    return true;
  }

  void reset() override {}

private:
  size_t block_;
};

class Fixture : public extension::Provider {
public:
  std::unique_ptr<Container> open(std::shared_ptr<Source> source, std::string_view type) override {
    if (type != "video/x-msvideo") {
      return nullptr;
    }
    auto avi = std::make_unique<Avi>(std::move(source));
    return avi->parse() ? std::move(avi) : nullptr;
  }

  std::unique_ptr<VideoDecoder> openVideo(const Track &track, unsigned) override {
    // I420, as the FourCC writes it.
    constexpr uint32_t kI420 = 0x49343230;
    if (track.codec != Codec::kRawVideo || track.tag != kI420 || track.width == 0 ||
        track.height == 0) {
      return nullptr;
    }
    return std::make_unique<Pictures>(track);
  }

  std::unique_ptr<AudioDecoder> openAudio(const Track &track) override {
    if (track.codec != Codec::kAdpcmIma || track.channels != 1 || track.blockAlign <= 4 ||
        track.rate == 0) {
      return nullptr;
    }
    return std::make_unique<Samples>(track);
  }
};
} // namespace

int main() {
  Fixture fixture;
  return desktop::media::extension::serve(fixture);
}
