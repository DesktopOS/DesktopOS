#include "reader.h"
#include <algorithm>
#include <array>

// AAC in ADTS frames, as .aac files and some streams keep it: a header before each frame, which
// says its length, the profile, the rate and the channels. The frames are indexed as the file is
// opened, since nothing else says where each is. See library/media/README.md#containers.
namespace desktop::media {
namespace {

constexpr std::array<uint32_t, 13> kRates = {96000, 88200, 64000, 48000, 44100, 32000, 24000,
                                             22050, 16000, 12000, 11025, 8000,  7350};

// Each frame holds 1,024 samples a channel, before any SBR doubles them.
constexpr uint32_t kSamplesPerFrame = 1024;

// The most frames indexed: over six hours at 48 kHz.
constexpr size_t kMostFrames = 1u << 20;

struct Header {
  uint32_t length = 0, headerLength = 0;
  uint8_t profile = 0, rateIndex = 0, channels = 0;
};

bool parseHeader(const uint8_t *bytes, Header &header) {
  if (bytes[0] != 0xff || (bytes[1] & 0xf6) != 0xf0) {
    return false;
  }
  header.headerLength = (bytes[1] & 0x1) ? 7 : 9;
  header.profile = bytes[2] >> 6;
  header.rateIndex = (bytes[2] >> 2) & 0xf;
  header.channels = static_cast<uint8_t>(((bytes[2] & 0x1) << 2) | (bytes[3] >> 6));
  header.length = (static_cast<uint32_t>(bytes[3] & 0x3) << 11) |
                  (static_cast<uint32_t>(bytes[4]) << 3) | (bytes[5] >> 5);
  // One raw data block a frame is all this reads.
  return header.rateIndex < kRates.size() && header.length > header.headerLength &&
         (bytes[6] & 0x3) == 0;
}

struct Frame {
  uint64_t offset = 0;
  uint32_t size = 0;
};

class AdtsCursor : public Cursor {
public:
  AdtsCursor(std::shared_ptr<Source> source, const std::vector<Frame> &frames, uint32_t rate)
      : source_(std::move(source)), frames_(frames), rate_(rate) {}

  bool next(Packet &packet) override {
    if (at_ >= frames_.size()) {
      return false;
    }
    const auto &frame = frames_[at_];
    packet.data.resize(frame.size);
    if (!source_->read(frame.offset, packet.data.data(), frame.size)) {
      return false;
    }
    packet.pts = timeOf(at_);
    packet.duration = timeOf(at_ + 1) - packet.pts;
    packet.key = true;
    ++at_;
    return true;
  }

  Time seek(Time time) override {
    auto frame = time <= 0 ? 0
                           : static_cast<size_t>(static_cast<uint64_t>(time) * rate_ /
                                                 (1000000ull * kSamplesPerFrame));
    at_ = std::min(frame, frames_.empty() ? 0 : frames_.size() - 1);
    return timeOf(at_);
  }

private:
  Time timeOf(size_t frame) const {
    return static_cast<Time>(frame * kSamplesPerFrame * 1000000ull / rate_);
  }

  std::shared_ptr<Source> source_;
  const std::vector<Frame> &frames_;
  uint32_t rate_;
  size_t at_ = 0;
};

class Adts : public Container {
public:
  explicit Adts(std::shared_ptr<Source> source) : source_(std::move(source)) {}

  bool parse() {
    auto length = source_->length();
    uint64_t at = 0;
    Header first;
    uint8_t bytes[9];
    while (length - at >= 9 && frames_.size() < kMostFrames) {
      Header header;
      if (!source_->read(at, bytes, 9) || !parseHeader(bytes, header)) {
        break;
      }
      if (frames_.empty()) {
        first = header;
      } else if (header.rateIndex != first.rateIndex || header.profile != first.profile) {
        break;
      }
      if (header.length > length - at) {
        break;
      }
      frames_.push_back({at + header.headerLength, header.length - header.headerLength});
      at += header.length;
    }
    if (frames_.empty()) {
      return false;
    }

    // The configuration a decoder takes for these frames: their object type, rate and channels.
    Track track;
    track.codec = Codec::kAac;
    track.rate = kRates[first.rateIndex];
    track.channels = first.channels;
    auto objectType = static_cast<uint8_t>(first.profile + 1);
    track.config = {static_cast<uint8_t>((objectType << 3) | (first.rateIndex >> 1)),
                    static_cast<uint8_t>(((first.rateIndex & 1) << 7) | (first.channels << 3))};
    track.duration = static_cast<Time>(frames_.size() * kSamplesPerFrame * 1000000ull / track.rate);
    rate_ = track.rate;
    duration = track.duration;
    format = "AAC";
    tracks.push_back(std::move(track));
    return true;
  }

  std::unique_ptr<Cursor> cursor(size_t track) override {
    if (track != 0) {
      return nullptr;
    }
    return std::make_unique<AdtsCursor>(source_, frames_, rate_);
  }

private:
  std::shared_ptr<Source> source_;
  std::vector<Frame> frames_;
  uint32_t rate_ = 0;
};
} // namespace

bool isAdts(std::span<const uint8_t> head) {
  Header header;
  return head.size() >= 9 && parseHeader(head.data(), header);
}

std::unique_ptr<Container> openAdts(std::shared_ptr<Source> source) {
  auto container = std::make_unique<Adts>(std::move(source));
  if (!container->parse()) {
    return nullptr;
  }
  return container;
}
} // namespace desktop::media
