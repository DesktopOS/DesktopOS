// The media engine's small sound decoders (sounds.cpp), on the build machine: PCM in each layout,
// QuickTime's PCM, MP3 as Matroska carries it against dr_mp3 reading the whole file, FLAC from MP4
// and from Matroska, and Apple Lossless that Apple's encoder makes, which must come back exactly.
// See library/media/README.md#decoders.
#include "decoders.h"
#include <ALACAudioTypes.h>
#include <ALACEncoder.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <dr_mp3.h>
#include <fstream>
#include <iterator>
#include <media/media.h>
#include <mkvmuxer/mkvmuxer.h>
#include <string>
#include <vector>

namespace {

using desktop::media::Codec;
using desktop::media::Packet;
using desktop::media::Track;

int failures = 0;

void expect(bool condition, const char *what) {
  if (!condition) {
    std::fprintf(stderr, "FAILED: %s\n", what);
    ++failures;
  }
}

std::vector<uint8_t> clip(const char *name) {
  std::ifstream file(std::string(TEST_DATA) + "/" + name, std::ios::binary);
  return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

// Everything `decoder` makes of `packets`.
std::vector<int16_t> decodeAll(desktop::media::AudioDecoder &decoder,
                               const std::vector<Packet> &packets) {
  std::vector<int16_t> samples;
  for (const auto &packet : packets) {
    expect(decoder.decode(packet, samples), "a packet decoded");
  }
  return samples;
}

// Every packet of a container's first sound, and the track.
std::vector<Packet> packetsOf(desktop::media::Container &container, Track &track) {
  std::vector<Packet> packets;
  for (size_t index = 0; index < container.tracks.size(); ++index) {
    if (container.tracks[index].video) {
      continue;
    }
    track = container.tracks[index];
    auto cursor = container.cursor(index);
    Packet packet;
    while (cursor && cursor->next(packet)) {
      packets.push_back(packet);
    }
    break;
  }
  return packets;
}

int peak(const std::vector<int16_t> &samples) {
  int most = 0;
  for (auto sample : samples) {
    most = std::max(most, std::abs(static_cast<int>(sample)));
  }
  return most;
}

// Bytes in memory, as libwebm's muxer writes a file.
class Written : public mkvmuxer::IMkvWriter {
public:
  mkvmuxer::int32 Write(const void *from, mkvmuxer::uint32 size) override {
    if (at_ + size > bytes.size()) {
      bytes.resize(at_ + size);
    }
    std::memcpy(bytes.data() + at_, from, size);
    at_ += size;
    return 0;
  }
  mkvmuxer::int64 Position() const override { return static_cast<mkvmuxer::int64>(at_); }
  mkvmuxer::int32 Position(mkvmuxer::int64 position) override {
    at_ = static_cast<size_t>(position);
    return 0;
  }
  bool Seekable() const override { return true; }
  void ElementStartNotify(mkvmuxer::uint64, mkvmuxer::int64) override {}

  std::vector<uint8_t> bytes;

private:
  size_t at_ = 0;
};

// A Matroska file of one sound track of `id`, configured by `specific`, holding `packets`, each
// `step` nanoseconds after the last, read back.
std::unique_ptr<desktop::media::Container>
matroska(const char *id, const std::vector<uint8_t> &specific, uint32_t rate, uint32_t channels,
         const std::vector<std::vector<uint8_t>> &packets, uint64_t step) {
  Written written;
  mkvmuxer::Segment segment;
  segment.Init(&written);
  auto number = segment.AddAudioTrack(static_cast<int>(rate), static_cast<int>(channels), 0);
  auto *track = segment.GetTrackByNumber(number);
  track->set_codec_id(id);
  if (!specific.empty()) {
    track->SetCodecPrivate(specific.data(), specific.size());
  }
  uint64_t at = 0;
  for (const auto &packet : packets) {
    segment.AddFrame(packet.data(), packet.size(), number, at, true);
    at += step;
  }
  segment.Finalize();
  return desktop::media::open(desktop::media::fromMemory(std::move(written.bytes)));
}

// A sample of `bits` bits, or a floating-point one, of `value` in -1 to 1, in either byte order.
std::vector<uint8_t> encoded(double value, int bits, bool floating, bool bigEndian, bool signed8) {
  uint64_t raw = 0;
  if (floating && bits == 32) {
    auto sample = static_cast<float>(value);
    uint32_t narrow = 0;
    std::memcpy(&narrow, &sample, sizeof(narrow));
    raw = narrow;
  } else if (floating) {
    std::memcpy(&raw, &value, sizeof(raw));
  } else {
    auto scaled = static_cast<int64_t>(std::llround(std::ldexp(value, bits - 1)));
    if (bits == 8 && !signed8) {
      scaled += 128;
    }
    raw = static_cast<uint64_t>(scaled);
  }
  std::vector<uint8_t> bytes(static_cast<size_t>(bits / 8));
  for (size_t index = 0; index < bytes.size(); ++index) {
    auto byte = static_cast<uint8_t>(raw >> (8 * index));
    bytes[bigEndian ? bytes.size() - 1 - index : index] = byte;
  }
  return bytes;
}

// Each of PCM's layouts, of three channels, gives its front left and right as 16-bit samples.
void pcmLayouts() {
  struct Layout {
    int bits;
    bool floating, bigEndian, signed8;
  };
  for (auto layout : {Layout{8, false, false, false}, Layout{8, false, false, true},
                      Layout{16, false, false, false}, Layout{16, false, true, false},
                      Layout{24, false, false, false}, Layout{24, false, true, false},
                      Layout{32, false, false, false}, Layout{32, true, false, false},
                      Layout{32, true, true, false}, Layout{64, true, false, false}}) {
    Track track;
    track.codec = Codec::kPcm;
    track.channels = 3;
    track.rate = 48000;
    track.bits = static_cast<uint16_t>(layout.bits);
    track.floating = layout.floating;
    track.bigEndian = layout.bigEndian;
    track.tag = layout.signed8 ? 0x74776f73 : 0;
    auto decoder = desktop::media::openSmallAudio(track);
    expect(decoder && decoder->channels == 2 && decoder->rate == 48000, "PCM opened");
    if (!decoder) {
      continue;
    }
    Packet packet;
    for (int frame = 0; frame < 4; ++frame) {
      for (double value : {0.5, -0.25, 0.75}) {
        auto bytes = encoded(value, layout.bits, layout.floating, layout.bigEndian, layout.signed8);
        packet.data.insert(packet.data.end(), bytes.begin(), bytes.end());
      }
    }
    std::vector<int16_t> samples;
    decoder->decode(packet, samples);
    auto right = samples.size() == 8;
    for (size_t at = 0; right && at < samples.size(); at += 2) {
      right = std::abs(samples[at] - 16384) <= 1 && std::abs(samples[at + 1] + 8192) <= 1;
    }
    if (!right) {
      std::fprintf(stderr, "PCM of %d bits%s%s%s: %zu samples, first %d %d\n", layout.bits,
                   layout.floating ? ", floating" : "", layout.bigEndian ? ", big-endian" : "",
                   layout.signed8 ? ", signed" : "", samples.size(),
                   samples.empty() ? 0 : samples[0], samples.size() < 2 ? 0 : samples[1]);
    }
    expect(right, "PCM's front left and right were decoded");
  }
}

// QuickTime's big-endian PCM, read a chunk at a time, lasts as long as its track says.
void quickTimePcm() {
  auto container = desktop::media::open(
      desktop::media::openFile((std::string(TEST_DATA) + "/bear_pcm_s16be.mov").c_str()));
  expect(bool(container), "bear_pcm_s16be.mov opened");
  if (!container) {
    return;
  }
  Track track;
  auto packets = packetsOf(*container, track);
  auto decoder = desktop::media::openSmallAudio(track);
  expect(bool(decoder), "QuickTime's PCM has a decoder");
  if (!decoder) {
    return;
  }
  auto samples = decodeAll(*decoder, packets);
  auto seconds = static_cast<double>(samples.size()) / decoder->channels / decoder->rate;
  auto lasts = static_cast<double>(track.duration) / 1e6;
  expect(std::abs(seconds - lasts) < 0.05 && peak(samples) > 1000,
         "QuickTime's PCM decoded for as long as it lasts");
}

// An MPEG audio frame's length in bytes, from its header, or 0 for none.
size_t mpegFrame(const uint8_t *at, size_t left, uint32_t &rate, uint32_t &channels) {
  if (left < 4 || at[0] != 0xff || (at[1] & 0xe0) != 0xe0) {
    return 0;
  }
  auto version = (at[1] >> 3) & 3, layer = (at[1] >> 1) & 3;
  auto bitrate = at[2] >> 4, sampling = (at[2] >> 2) & 3, padding = (at[2] >> 1) & 1;
  if (version == 1 || layer != 1 || bitrate == 0 || bitrate == 15 || sampling == 3) {
    return 0;
  }
  constexpr int kV1[] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320};
  constexpr int kV2[] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160};
  constexpr uint32_t kRates[] = {44100, 48000, 32000};
  auto mpeg1 = version == 3;
  rate = kRates[sampling] >> (mpeg1 ? 0 : version == 2 ? 1 : 2);
  channels = (at[3] >> 6) == 3 ? 1 : 2;
  auto kbits = (mpeg1 ? kV1 : kV2)[bitrate];
  return static_cast<size_t>((mpeg1 ? 144 : 72) * kbits * 1000 / static_cast<int>(rate) + padding);
}

// MP3 as Matroska carries it, a frame to a block, decodes as dr_mp3 decodes the whole file.
void mp3InMatroska() {
  auto file = clip("sfx.mp3");
  size_t at = 0;
  // Past an ID3 tag, whose size is in seven-bit bytes.
  if (file.size() > 10 && std::memcmp(file.data(), "ID3", 3) == 0) {
    at = 10 + (static_cast<size_t>(file[6]) << 21 | static_cast<size_t>(file[7]) << 14 |
               static_cast<size_t>(file[8]) << 7 | file[9]);
  }
  std::vector<std::vector<uint8_t>> frames;
  uint32_t rate = 0, channels = 0;
  while (at < file.size()) {
    auto size = mpegFrame(file.data() + at, file.size() - at, rate, channels);
    if (size == 0 || size > file.size() - at) {
      break;
    }
    frames.emplace_back(file.begin() + static_cast<ptrdiff_t>(at),
                        file.begin() + static_cast<ptrdiff_t>(at + size));
    at += size;
  }
  expect(frames.size() > 3, "sfx.mp3's frames were found");
  auto container =
      matroska("A_MPEG/L3", {}, rate, channels, frames, 1152ull * 1000000000ull / rate);
  Track track;
  auto packets = container ? packetsOf(*container, track) : std::vector<Packet>();
  expect(track.codec == Codec::kMp3 && packets.size() == frames.size(),
         "MP3 in Matroska was read a frame at a time");
  auto decoder = desktop::media::openSmallAudio(track);
  expect(bool(decoder), "MP3 in Matroska has a decoder");
  if (!decoder) {
    return;
  }
  auto samples = decodeAll(*decoder, packets);

  drmp3_config config{};
  drmp3_uint64 count = 0;
  auto *whole =
      drmp3_open_memory_and_read_pcm_frames_s16(file.data(), file.size(), &config, &count, nullptr);
  std::vector<int16_t> reference(whole, whole + count * config.channels);
  drmp3_free(whole, nullptr);
  // The whole file's reader leaves out an encoder's information frame, which decodes to silence,
  // and the delay and padding it names, which a container's packets keep; so the reference is the
  // decoded samples from some place on.
  auto agree = !reference.empty() && samples.size() >= reference.size();
  if (agree) {
    agree = false;
    for (size_t from = 0; !agree && from + reference.size() <= samples.size(); ++from) {
      agree = std::equal(reference.begin(), reference.end(),
                         samples.begin() + static_cast<ptrdiff_t>(from));
    }
  }
  if (!agree) {
    std::fprintf(stderr, "MP3: %zu frames, %zu samples at %u Hz x %u, against %zu at %u Hz x %u\n",
                 frames.size(), samples.size(), decoder->rate, decoder->channels, reference.size(),
                 config.sampleRate, config.channels);
  }
  expect(decoder->rate == config.sampleRate && decoder->channels == config.channels && agree &&
             peak(samples) > 1000,
         "MP3 in Matroska decoded as the whole file does");
}

// FLAC in MP4, configured by its dfLa box, decodes for as long as it lasts, and the same frames in
// Matroska, configured as Matroska is, decode to the same.
void flacInContainers() {
  auto container = desktop::media::open(
      desktop::media::openFile((std::string(TEST_DATA) + "/sfx-flac.mp4").c_str()));
  expect(bool(container), "sfx-flac.mp4 opened");
  if (!container) {
    return;
  }
  Track track;
  auto packets = packetsOf(*container, track);
  expect(track.codec == Codec::kFlac && track.config.size() >= 42 &&
             std::memcmp(track.config.data(), "fLaC", 4) == 0,
         "FLAC in MP4 is configured by its marker and metadata blocks");
  auto decoder = desktop::media::openSmallAudio(track);
  expect(bool(decoder), "FLAC in MP4 has a decoder");
  if (!decoder) {
    return;
  }
  auto samples = decodeAll(*decoder, packets);
  auto seconds = static_cast<double>(samples.size()) / decoder->channels / decoder->rate;
  auto lasts = static_cast<double>(track.duration) / 1e6;
  expect(std::abs(seconds - lasts) < 0.1 && peak(samples) > 1000,
         "FLAC in MP4 decoded for as long as it lasts");

  std::vector<std::vector<uint8_t>> frames;
  for (const auto &packet : packets) {
    frames.push_back(packet.data);
  }
  auto again = matroska("A_FLAC", track.config, decoder->rate, decoder->channels, frames, 1000000);
  Track matroskaTrack;
  auto matroskaPackets = again ? packetsOf(*again, matroskaTrack) : std::vector<Packet>();
  auto matroskaDecoder = desktop::media::openSmallAudio(matroskaTrack);
  expect(matroskaDecoder && decodeAll(*matroskaDecoder, matroskaPackets) == samples,
         "FLAC in Matroska decoded to the same");
}

// Apple Lossless the encoder makes of tones in each channel, which decodes to them exactly, or to
// their top 16 bits; and the same in Matroska.
void alacRoundTrip() {
  struct Shape {
    uint32_t channels, bits;
  };
  for (auto shape : {Shape{2, 16}, Shape{2, 24}, Shape{3, 16}}) {
    constexpr uint32_t kRate = 44100, kFrames = 3 * kALACDefaultFrameSize + 100;
    auto bytes = shape.bits / 8;
    std::vector<int32_t> tones(static_cast<size_t>(kFrames) * shape.channels);
    for (uint32_t frame = 0; frame < kFrames; ++frame) {
      for (uint32_t channel = 0; channel < shape.channels; ++channel) {
        auto hertz = 220.0 * (channel + 1);
        tones[frame * shape.channels + channel] =
            static_cast<int32_t>(std::lround(std::sin(2 * M_PI * hertz * frame / kRate) * 0.6 *
                                             std::ldexp(1.0, static_cast<int>(shape.bits) - 1)));
      }
    }
    std::vector<uint8_t> pcm;
    for (auto tone : tones) {
      for (uint32_t byte = 0; byte < bytes; ++byte) {
        pcm.push_back(static_cast<uint8_t>(tone >> (8 * byte)));
      }
    }

    AudioFormatDescription input{};
    input.mSampleRate = kRate;
    input.mFormatID = kALACFormatLinearPCM;
    input.mFormatFlags = kALACFormatFlagIsSignedInteger | kALACFormatFlagIsPacked;
    input.mBytesPerFrame = input.mBytesPerPacket = bytes * shape.channels;
    input.mFramesPerPacket = 1;
    input.mChannelsPerFrame = shape.channels;
    input.mBitsPerChannel = shape.bits;
    AudioFormatDescription output{};
    output.mSampleRate = kRate;
    output.mFormatID = kALACFormatAppleLossless;
    // The encoder's own test utility's name for the source's bits: 1 for 16, 3 for 24.
    output.mFormatFlags = shape.bits == 16 ? 1 : 3;
    output.mFramesPerPacket = kALACDefaultFrameSize;
    output.mChannelsPerFrame = shape.channels;
    ALACEncoder encoder;
    encoder.SetFrameSize(kALACDefaultFrameSize);
    encoder.InitializeEncoder(output);
    std::vector<std::vector<uint8_t>> frames;
    std::vector<uint8_t> written(kALACDefaultFrameSize * shape.channels * 4 + 64);
    for (size_t at = 0; at < pcm.size();) {
      auto take = std::min<size_t>(pcm.size() - at, kALACDefaultFrameSize * input.mBytesPerFrame);
      auto size = static_cast<int32_t>(take);
      encoder.Encode(input, output, pcm.data() + at, written.data(), &size);
      frames.emplace_back(written.begin(), written.begin() + size);
      at += take;
    }
    std::vector<uint8_t> cookie(encoder.GetMagicCookieSize(shape.channels));
    auto cookieSize = static_cast<uint32_t>(cookie.size());
    encoder.GetMagicCookie(cookie.data(), &cookieSize);
    cookie.resize(sizeof(ALACSpecificConfig));

    // The front left and right: the first two of two, the second and third of three.
    std::vector<int16_t> expected;
    auto left = shape.channels == 3 ? 1u : 0u;
    for (uint32_t frame = 0; frame < kFrames; ++frame) {
      for (auto channel : {left, left + 1}) {
        expected.push_back(
            static_cast<int16_t>(tones[frame * shape.channels + channel] >> (shape.bits - 16)));
      }
    }

    Track track;
    track.codec = Codec::kAlac;
    track.config = cookie;
    auto decoder = desktop::media::openSmallAudio(track);
    expect(decoder && decoder->rate == kRate && decoder->channels == 2, "ALAC opened");
    if (!decoder) {
      continue;
    }
    std::vector<Packet> packets;
    for (const auto &frame : frames) {
      packets.push_back({frame, 0, 0, true});
    }
    auto decoded = decodeAll(*decoder, packets);
    if (decoded != expected) {
      std::fprintf(stderr, "ALAC of %u channels of %u bits: %zu samples of %zu\n", shape.channels,
                   shape.bits, decoded.size(), expected.size());
    }
    expect(decoded == expected, "ALAC decoded to what was encoded");

    auto again = matroska("A_ALAC", cookie, kRate, shape.channels, frames,
                          uint64_t{kALACDefaultFrameSize} * 1000000000ull / kRate);
    Track matroskaTrack;
    auto matroskaPackets = again ? packetsOf(*again, matroskaTrack) : std::vector<Packet>();
    auto matroskaDecoder = desktop::media::openSmallAudio(matroskaTrack);
    expect(matroskaTrack.codec == Codec::kAlac && matroskaDecoder &&
               decodeAll(*matroskaDecoder, matroskaPackets) == expected,
           "ALAC in Matroska decoded to what was encoded");
  }
}
} // namespace

int main() {
  pcmLayouts();
  quickTimePcm();
  mp3InMatroska();
  flacInContainers();
  alacRoundTrip();
  return failures ? 1 : 0;
}
