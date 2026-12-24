// The media engine's containers and picture drawing, on the build machine, reading the clips in
// external/chromium/media/test/data. See library/media/README.md.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <media/media.h>
#include <memory>
#include <mkvmuxer/mkvmuxer.h>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

int failures = 0;

void expect(bool condition, const char *what) {
  if (!condition) {
    std::fprintf(stderr, "FAILED: %s\n", what);
    ++failures;
  }
}

std::string clip(const char *name) { return std::string(TEST_DATA) + "/" + name; }

std::unique_ptr<desktop::media::Container> opened(const char *name) {
  return desktop::media::open(desktop::media::openFile(clip(name).c_str()));
}

void describe(const char *name, const desktop::media::Container &container) {
  std::fprintf(stderr, "%s: %s, %lld us\n", name, container.format.c_str(),
               static_cast<long long>(container.duration));
  for (const auto &track : container.tracks) {
    std::fprintf(stderr, "  %s %s %ux%u turned %d, %u Hz %u channels, %lld us, delay %llu\n",
                 track.video ? "video" : "sound", desktop::media::nameOf(track.codec), track.width,
                 track.height, track.rotation, track.rate, track.channels,
                 static_cast<long long>(track.duration),
                 static_cast<unsigned long long>(track.delay));
  }
}

// Every packet of `track`, counting them, the key ones, and checking that presentation times are
// sane and the bytes are there.
struct Counted {
  size_t packets = 0, keys = 0;
  desktop::media::Time first = 0, last = 0;
};

Counted count(desktop::media::Container &container, size_t track) {
  Counted counted;
  auto cursor = container.cursor(track);
  desktop::media::Packet packet;
  while (cursor && cursor->next(packet)) {
    if (counted.packets == 0) {
      counted.first = packet.pts;
    }
    counted.last = std::max(counted.last, packet.pts);
    ++counted.packets;
    counted.keys += packet.key;
    expect(!packet.data.empty(), "a packet held no bytes");
  }
  return counted;
}

void mp4() {
  using desktop::media::Codec;
  auto bear = opened("bear.mp4");
  expect(bool(bear), "bear.mp4 did not open");
  if (!bear) {
    return;
  }
  describe("bear.mp4", *bear);
  expect(bear->format == "MP4", "bear.mp4 was not MP4");
  expect(bear->tracks.size() == 2, "bear.mp4 did not have two tracks");
  for (size_t index = 0; index < bear->tracks.size(); ++index) {
    const auto &track = bear->tracks[index];
    auto counted = count(*bear, index);
    std::fprintf(stderr, "  track %zu: %zu packets, %zu key, %lld..%lld us\n", index,
                 counted.packets, counted.keys, static_cast<long long>(counted.first),
                 static_cast<long long>(counted.last));
    if (track.video) {
      expect(track.codec == Codec::kH264 && track.config.size() > 7 && track.config[0] == 1,
             "bear.mp4's video was not H.264 with its configuration");
      expect(track.width > 0 && track.height > 0 && track.rotation == 0,
             "bear.mp4's video had no size");
      expect(counted.packets > 10 && counted.keys >= 1 && counted.keys < counted.packets,
             "bear.mp4's video did not have key and other frames");
      expect(counted.first >= 0 && counted.first < 100000,
             "bear.mp4's first picture was not presented at the start");
    } else {
      expect(track.codec == Codec::kAac && track.config.size() >= 2 && track.rate > 0,
             "bear.mp4's sound was not AAC with its configuration");
      expect(counted.packets > 10 && counted.keys == counted.packets,
             "bear.mp4's sound frames were not all key frames");
    }
  }
  expect(bear->duration > 500000 && bear->duration < 5000000, "bear.mp4 did not last a second");

  // Seeking goes to a key frame at or before the time, and on from there.
  for (size_t index = 0; index < bear->tracks.size(); ++index) {
    if (!bear->tracks[index].video) {
      continue;
    }
    auto cursor = bear->cursor(index);
    auto at = cursor->seek(bear->duration / 2);
    desktop::media::Packet packet;
    expect(at <= bear->duration / 2, "a seek went past the time asked for");
    expect(cursor->next(packet) && packet.key && packet.pts == at,
           "a seek did not go to a key frame");
    auto start = cursor->seek(0);
    expect(cursor->next(packet) && packet.key && packet.pts == start && start < 100000,
           "a seek to the start did not go to the first key frame");
  }

  auto turned = opened("bear_rotate_90.mp4");
  auto upright = opened("bear_rotate_0.mp4");
  expect(turned && upright, "the turned clips did not open");
  if (turned && upright) {
    describe("bear_rotate_90.mp4", *turned);
    expect(turned->tracks.at(0).rotation == 90 && upright->tracks.at(0).rotation == 0,
           "a turned clip did not say it was turned a quarter clockwise");
  }

  auto av1 = opened("bear-av1-opus.mp4");
  expect(bool(av1), "bear-av1-opus.mp4 did not open");
  if (av1) {
    describe("bear-av1-opus.mp4", *av1);
    bool video = false, sound = false;
    for (const auto &track : av1->tracks) {
      video |= track.video && track.codec == Codec::kAv1;
      sound |= !track.video && track.codec == Codec::kOpus && track.config.size() >= 19 &&
               std::string(track.config.begin(), track.config.begin() + 8) == "OpusHead";
    }
    expect(video && sound, "bear-av1-opus.mp4 was not AV1 with Opus");
  }

  // A fragmented file's samples are in its fragments.
  auto fragmented = opened("bear-640x360-a_frag.mp4");
  expect(bool(fragmented), "bear-640x360-a_frag.mp4 did not open");
  if (fragmented) {
    describe("bear-640x360-a_frag.mp4", *fragmented);
    expect(fragmented->tracks.size() == 1 && !fragmented->tracks[0].video,
           "bear-640x360-a_frag.mp4 was not one sound");
    auto counted = count(*fragmented, 0);
    expect(counted.packets > 10, "bear-640x360-a_frag.mp4's fragments held no samples");
    expect(fragmented->duration > 500000, "bear-640x360-a_frag.mp4 did not say how long it was");
  }
}

// A WebM file's tracks, read and sought in, and a Matroska file that says nothing of how long it
// lasts, which its last block says instead.
void matroska() {
  using desktop::media::Codec;
  auto bear = opened("bear.webm");
  expect(bool(bear), "bear.webm did not open");
  if (bear) {
    describe("bear.webm", *bear);
    expect(bear->format == "WebM" && bear->tracks.size() == 2,
           "bear.webm was not WebM's two tracks");
    for (size_t index = 0; index < bear->tracks.size(); ++index) {
      const auto &track = bear->tracks[index];
      auto counted = count(*bear, index);
      if (track.video) {
        expect(track.codec == Codec::kVp8 && track.width == 320 && track.height == 180,
               "bear.webm's video was not VP8");
        expect(counted.packets > 10 && counted.keys >= 1 && counted.keys < counted.packets,
               "bear.webm's video did not have key and other frames");
        auto cursor = bear->cursor(index);
        auto at = cursor->seek(bear->duration / 2);
        desktop::media::Packet packet;
        expect(at <= bear->duration / 2 && cursor->next(packet) && packet.key && packet.pts == at,
               "a WebM seek did not go to a key frame at or before the time");
      } else {
        expect(track.codec == Codec::kVorbis && track.config.size() > 3 && track.config[0] == 2 &&
                   track.rate == 44100,
               "bear.webm's sound was not Vorbis with its headers");
        expect(counted.packets > 10, "bear.webm's sound had no packets");
      }
    }
  }
  auto undated = opened("testsrc-no-durations-h264.mkv");
  expect(bool(undated), "testsrc-no-durations-h264.mkv did not open");
  if (undated) {
    describe("testsrc-no-durations-h264.mkv", *undated);
    expect(undated->format == "Matroska" && undated->tracks.size() == 1 &&
               undated->tracks[0].codec == Codec::kH264 && undated->duration > 500000,
           "a Matroska file without its length did not take its last block's time");
  }
}

// Bytes in memory, written as libwebm's muxer writes a file, going back to fill in sizes, or as it
// writes a stream, which it cannot go back in.
class Written : public mkvmuxer::IMkvWriter {
public:
  explicit Written(bool seekable) : seekable_(seekable) {}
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
    if (!seekable_ || position < 0) {
      return -1;
    }
    at_ = static_cast<size_t>(position);
    return 0;
  }
  bool Seekable() const override { return seekable_; }
  void ElementStartNotify(mkvmuxer::uint64, mkvmuxer::int64) override {}

  std::vector<uint8_t> bytes;

private:
  bool seekable_;
  size_t at_ = 0;
};

// What containers say their samples are: an MP4's colour information, light level and mastering
// display, VP9's configuration where there is no colour information, and Matroska's colours. The
// clips' own boxes are written over with others of the same length in all.
void colors() {
  using desktop::media::Color;
  auto read = [](const char *name) {
    std::ifstream file(clip(name), std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(file),
                                std::istreambuf_iterator<char>());
  };
  auto colorOf = [](std::vector<uint8_t> bytes) {
    auto container = desktop::media::open(desktop::media::fromMemory(std::move(bytes)));
    return container && !container->tracks.empty() ? container->tracks[0].color : Color{0, 0, 0};
  };
  // Where a box's type is.
  auto find = [](std::vector<uint8_t> &bytes, const char *type) {
    return std::search(bytes.begin(), bytes.end(), type, type + 4);
  };
  auto plain = read("four-colors-hevc.mp4");
  expect(colorOf(plain) == Color{1, 1, 1}, "an MP4's BT.709 was not read");

  auto hdr = plain;
  auto information = find(hdr, "colr"), after = find(hdr, "pasp");
  expect(information != hdr.end() && after == information + 19 && find(hdr, "btrt") == after + 16,
         "four-colors-hevc.mp4 no longer has its colour information, aspect and bit rate together");
  if (information == hdr.end() || after != information + 19) {
    return;
  }
  const uint8_t bt2020[] = {0, 9, 0, 16, 0, 9, 0x80};
  std::ranges::copy(bt2020, information + 8);
  expect(colorOf(hdr) == Color{9, 16, 9, true},
         "an MP4's BT.2020, PQ and full range were not read");
  // A light level of 1200 cd/m², and an empty box to fill the 36 bytes.
  const uint8_t level[] = {0, 0,   0, 12, 'c', 'l', 'l', 'i', 0x04, 0xb0,
                           0, 100, 0, 0,  0,   24,  'f', 'r', 'e',  'e'};
  std::ranges::copy(level, after - 4);
  expect(colorOf(hdr) == Color{9, 16, 9, true, 1200}, "an MP4's content light level was not read");
  // A mastering display of 4000 cd/m² in place of all three.
  auto mastered = plain;
  const uint8_t display[] = {0, 0, 0, 32, 'm', 'd', 'c', 'v', 0,   0,   0,   0,    0,    0,
                             0, 0, 0, 0,  0,   0,   0,   0,   0,   0,   2,   0x62, 0x5a, 0,
                             0, 0, 0, 50, 0,   0,   0,   23,  'f', 'r', 'e', 'e'};
  std::ranges::copy(display, find(mastered, "colr") - 4);
  expect(colorOf(mastered) == Color{2, 2, 2, false, 4000},
         "an MP4's mastering display was not read");

  auto vp9 = read("bear-320x240-v_frag-vp9.mp4");
  expect(colorOf(vp9) == Color{}, "VP9 that says nothing of its colors was read as saying some");
  auto configuration = find(vp9, "vpcC");
  expect(configuration != vp9.end(), "bear-320x240-v_frag-vp9.mp4 has no VP9 configuration");
  if (configuration != vp9.end()) {
    // After its type, version and flags, profile, level, and depth and range.
    const uint8_t hlg[] = {9, 18, 9};
    std::ranges::copy(hlg, configuration + 11);
    expect(colorOf(vp9) == Color{9, 18, 9}, "VP9's configuration was not read for its colors");
  }

  Written written(true);
  mkvmuxer::Segment segment;
  segment.Init(&written);
  auto *track = static_cast<mkvmuxer::VideoTrack *>(
      segment.GetTrackByNumber(segment.AddVideoTrack(320, 240, 0)));
  track->set_codec_id("V_VP9");
  mkvmuxer::Colour colour;
  colour.set_primaries(9);
  colour.set_transfer_characteristics(16);
  colour.set_matrix_coefficients(9);
  colour.set_range(1);
  mkvmuxer::MasteringMetadata mastering;
  mastering.set_luminance_max(600);
  mastering.set_luminance_min(0.01f);
  colour.SetMasteringMetadata(mastering);
  track->SetColour(colour);
  std::vector<uint8_t> frame(5000, 0x55);
  segment.AddFrame(frame.data(), frame.size(), 1, 0, true);
  expect(segment.Finalize(), "a Matroska film with colours was not written");
  expect(colorOf(written.bytes) == Color{9, 16, 9, false, 600}, "Matroska's colours were not read");

  // What the container leaves out is the stream's.
  expect(
      (Color{9, 2, 2, false, 0}.over({1, 16, 9, true, 1000}) == Color{9, 16, 9, true, 1000}) &&
          (Color{9, 16, 9, false, 600}.over({1, 1, 1, true, 1000}) == Color{9, 16, 9, false, 600}),
      "a stream's colors did not fill in the container's");
}

// A film as ffmpeg, mkvmerge and libwebm's muxer write them: a cluster from each key picture, one
// every two seconds, so each cluster is larger than a volume's fault; the sound's packets between
// the pictures; and cues, after the clusters, naming the key pictures alone. `cued` false leaves
// the cues out; `streamed` writes it as a stream, saying neither its length nor its clusters'
// sizes.
constexpr uint64_t kFilmSeconds = 120;
constexpr uint64_t kPicturesASecond = 30, kSoundsASecond = 50;
constexpr uint64_t kPicture = 1000000000 / kPicturesASecond, kSound = 1000000000 / kSoundsASecond;

std::vector<uint8_t> film(bool cued, bool streamed) {
  Written written(!streamed);
  mkvmuxer::Segment segment;
  segment.Init(&written);
  segment.set_mode(streamed ? mkvmuxer::Segment::kLive : mkvmuxer::Segment::kFile);
  segment.OutputCues(cued);
  auto video = segment.AddVideoTrack(320, 240, 0);
  auto sound = segment.AddAudioTrack(48000, 2, 0);
  segment.CuesTrack(video);
  std::vector<uint8_t> picture(5000, 0x55), key(20000, 0xaa), samples(200, 0x33);
  uint64_t pictures = 0, sounds = 0;
  while (pictures < kFilmSeconds * kPicturesASecond || sounds < kFilmSeconds * kSoundsASecond) {
    auto pictureAt = pictures * kPicture, soundAt = sounds * kSound;
    if (pictures < kFilmSeconds * kPicturesASecond &&
        (sounds >= kFilmSeconds * kSoundsASecond || pictureAt <= soundAt)) {
      auto isKey = pictures % (2 * kPicturesASecond) == 0;
      const auto &bytes = isKey ? key : picture;
      segment.AddFrame(bytes.data(), bytes.size(), video, pictureAt, isKey);
      ++pictures;
    } else {
      segment.AddFrame(samples.data(), samples.size(), sound, soundAt, true);
      ++sounds;
    }
  }
  segment.Finalize();
  return std::move(written.bytes);
}

// A source in memory that notes which 64 KB stretches reads reach, each a volume's fault.
class Noting : public desktop::media::Source {
public:
  static constexpr uint64_t kStretch = 64 * 1024;

  explicit Noting(std::vector<uint8_t> bytes)
      : bytes_(std::move(bytes)), reached_((bytes_.size() + kStretch - 1) / kStretch) {}
  uint64_t length() const override { return bytes_.size(); }
  bool read(uint64_t offset, void *into, size_t size) const override {
    if (offset > bytes_.size() || size > bytes_.size() - offset) {
      return false;
    }
    std::memcpy(into, bytes_.data() + offset, size);
    for (auto at = offset / kStretch; size && at <= (offset + size - 1) / kStretch; ++at) {
      reached_[at] = true;
    }
    return true;
  }

  size_t stretches() const { return reached_.size(); }
  size_t reached() const {
    return static_cast<size_t>(std::count(reached_.begin(), reached_.end(), true));
  }
  // The first stretch reached, or stretches() when none is.
  size_t firstReached() const {
    return static_cast<size_t>(std::find(reached_.begin(), reached_.end(), true) -
                               reached_.begin());
  }
  void forget() { std::fill(reached_.begin(), reached_.end(), false); }

private:
  std::vector<uint8_t> bytes_;
  mutable std::vector<bool> reached_;
};

// Films of many clusters: opening one reads its headers, cues and first cluster rather than every
// cluster's place, and a seek reads near where it goes, for the sound, which no cue names, too.
void manyClusters() {
  struct Case {
    const char *name;
    bool cued, streamed;
  };
  for (auto [name, cued, streamed] :
       {Case{"a cued film", true, false}, Case{"a film without cues", false, false},
        Case{"a streamed film", false, true}}) {
    auto noting = std::make_shared<Noting>(film(cued, streamed));
    auto container = desktop::media::open(noting);
    std::string what = name;
    expect(bool(container) && container->tracks.size() == 2, (what + " did not open").c_str());
    if (!container) {
      continue;
    }
    std::fprintf(stderr, "%s: %zu stretches of 64 KB, %zu read opening it, lasting %lld us\n", name,
                 noting->stretches(), noting->reached(),
                 static_cast<long long>(container->duration));
    // A streamed film says neither how long it is nor where its clusters are, so opening it reads
    // every cluster's place for its last block's time.
    if (!streamed) {
      expect(noting->reached() <= 4,
             (what + " read more than its headers, cues and first cluster as it opened").c_str());
    }
    auto lasting = static_cast<desktop::media::Time>(kFilmSeconds) * 1000000;
    expect(container->duration > lasting - 100000 && container->duration <= lasting,
           (what + " did not last as long as it was made to").c_str());

    size_t video = container->tracks[0].video ? 0 : 1, sound = 1 - video;
    constexpr desktop::media::Time kTo = 100000000 + 10000;
    noting->forget();
    auto sounds = container->cursor(sound);
    auto at = sounds->seek(kTo);
    desktop::media::Packet packet;
    expect(at <= kTo && at > kTo - static_cast<desktop::media::Time>(kSound / 1000) &&
               sounds->next(packet) && packet.pts == at,
           (what + "'s sound did not go to the packet at the time sought").c_str());
    if (cued) {
      expect(noting->firstReached() > noting->stretches() * 3 / 4 && noting->reached() <= 12,
             (what + "'s sound read far from where it was sought to").c_str());
    }
    noting->forget();
    auto pictures = container->cursor(video);
    at = pictures->seek(kTo);
    // The key picture at 100 s, as the file keeps its time, in milliseconds.
    auto keyAt =
        static_cast<desktop::media::Time>(100 * kPicturesASecond * kPicture / 1000000 * 1000);
    expect(at == keyAt && pictures->next(packet) && packet.key && packet.pts == at,
           (what + "'s pictures did not go to the key picture before the time").c_str());
    if (cued) {
      expect(noting->firstReached() > noting->stretches() * 3 / 4 && noting->reached() <= 12,
             (what + "'s pictures read far from where they were sought to").c_str());
    }

    // On from there to the end, through clusters reached by seeking rather than in order, and
    // every packet from the start, through those clusters again.
    size_t after = 1;
    while (sounds->next(packet)) {
      ++after;
    }
    expect(after == (kFilmSeconds - 100) * kSoundsASecond,
           (what + "'s sound did not go on to its end after a seek").c_str());
    auto counted = count(*container, sound);
    expect(counted.packets == kFilmSeconds * kSoundsASecond,
           (what + "'s sound did not have every packet").c_str());
    counted = count(*container, video);
    expect(counted.packets == kFilmSeconds * kPicturesASecond && counted.keys == kFilmSeconds / 2,
           (what + "'s pictures did not have every packet").c_str());
  }
}

void adts() {
  auto aac = opened("bear-audio-lc-aac.aac");
  expect(bool(aac), "bear-audio-lc-aac.aac did not open");
  if (!aac) {
    return;
  }
  describe("bear-audio-lc-aac.aac", *aac);
  expect(aac->format == "AAC" && aac->tracks.size() == 1, "an ADTS file was not one AAC sound");
  const auto &track = aac->tracks[0];
  expect(track.codec == desktop::media::Codec::kAac && track.config.size() == 2 &&
             (track.config[0] >> 3) == 2,
         "an ADTS file's configuration was not AAC-LC's");
  auto counted = count(*aac, 0);
  expect(counted.packets > 10 && counted.first == 0, "an ADTS file's frames were not read");
  auto cursor = aac->cursor(0);
  expect(cursor->seek(aac->duration / 2) <= aac->duration / 2, "an ADTS seek went too far");

  // Neither a picture's boxes nor text is taken for a container.
  const uint8_t avif[] = {0, 0, 0, 0x1c, 'f', 't', 'y', 'p', 'a', 'v', 'i', 'f', 0, 0, 0, 0};
  const uint8_t text[] = {'h', 'e', 'l', 'l', 'o', ' ', 'w', 'o', 'r', 'l', 'd', '\n'};
  expect(desktop::media::identify(avif).empty() && desktop::media::identify(text).empty(),
         "a picture or text was taken for a container");
}

// Every codec the system names has one name in a manifest and is found by it.
void vocabulary() {
  using desktop::media::Codec;
  for (const auto &each : desktop::media::kCodecNames) {
    expect(desktop::media::codecNamed(each.name) == each.codec &&
               desktop::media::manifestNameOf(each.codec) == each.name &&
               std::string_view(desktop::media::nameOf(each.codec)) == each.shown,
           "a codec's names did not lead back to it");
  }
  expect(desktop::media::codecNamed("") == Codec::kUnknown &&
             desktop::media::codecNamed("H.264") == Codec::kUnknown &&
             *desktop::media::nameOf(Codec::kUnknown) == 0,
         "a name that is no codec's was taken for one");
}

// The first bytes of `name`, as many as identify() looks at.
std::vector<uint8_t> headOf(const char *name) {
  std::ifstream file(clip(name), std::ios::binary);
  std::vector<uint8_t> head(desktop::media::kIdentifiedHead);
  file.read(reinterpret_cast<char *>(head.data()), static_cast<std::streamsize>(head.size()));
  head.resize(static_cast<size_t>(file.gcount()));
  return head;
}

// Each container is told by its first bytes, whether the engine reads it or leaves it to an
// extension, and is a type of the system's.
void identification() {
  struct Expected {
    const char *clip;
    std::string_view type;
  };
  const Expected expected[] = {
      {"bear.mp4", "video/mp4"},
      {"bear_pcm_s16be.mov", "video/quicktime"},
      {"bear.webm", "video/webm"},
      {"testsrc-no-durations-h264.mkv", "video/x-matroska"},
      {"bear-audio-lc-aac.aac", "audio/aac"},
      {"bear.avi", "video/x-msvideo"},
      {"bear.asf", "video/x-ms-asf"},
      {"bear.flv", "video/x-flv"},
      {"bear-audio-mp4a.69.ts", "video/mp2t"},
      {"bear.mpeg", "video/mpeg"},
      {"bear.ogv", "video/ogg"},
      {"bear.ac3", "audio/ac3"},
      {"bear.eac3", "audio/eac3"},
  };
  for (const auto &each : expected) {
    auto head = headOf(each.clip);
    auto type = desktop::media::identify(head);
    if (type != each.type) {
      std::fprintf(stderr, "%s was identified as \"%.*s\"\n", each.clip,
                   static_cast<int>(type.size()), type.data());
    }
    expect(type == each.type && desktop::media::isContainerType(type),
           "a container was not identified by its first bytes");
  }
  // An Ogg stream of sound alone is left to the recordings' own decoders.
  const uint8_t vorbis[] = {'O', 'g', 'g', 'S', 0, 2,   0,   0,   0,   0,   0,  0,
                            0,   0,   1,   0,   0, 0,   0,   0,   0,   0,   0,  0,
                            0,   0,   1,   30,  1, 'v', 'o', 'r', 'b', 'i', 's'};
  expect(desktop::media::identify(vorbis).empty(), "Ogg Vorbis was taken for a film");
}

// Codecs the engine names but leaves to extensions, as MP4 and QuickTime carry them.
void namedCodecs() {
  using desktop::media::Codec;
  struct Expected {
    const char *clip;
    Codec codec;
  };
  for (auto each : {Expected{"bear-ac3-only-frag.mp4", Codec::kAc3},
                    Expected{"bear-eac3-only-frag.mp4", Codec::kEac3}}) {
    auto container = opened(each.clip);
    auto found = container && std::any_of(container->tracks.begin(), container->tracks.end(),
                                          [&](const auto &track) {
                                            return !track.video && track.codec == each.codec;
                                          });
    if (container) {
      describe(each.clip, *container);
    }
    expect(found, "a sound's codec was not named");
  }

  // QuickTime's PCM is read a chunk of frames at a time, each frame a sample of every channel.
  auto movie = opened("bear_pcm_s16be.mov");
  expect(bool(movie), "bear_pcm_s16be.mov did not open");
  if (!movie) {
    return;
  }
  describe("bear_pcm_s16be.mov", *movie);
  for (size_t index = 0; index < movie->tracks.size(); ++index) {
    const auto &track = movie->tracks[index];
    if (track.video) {
      continue;
    }
    expect(track.codec == Codec::kPcm && track.bits == 16 && track.bigEndian && !track.floating &&
               track.channels > 0,
           "QuickTime's big-endian PCM was not described");
    auto cursor = movie->cursor(index);
    desktop::media::Packet packet;
    size_t packets = 0, bytes = 0;
    auto previous = std::numeric_limits<desktop::media::Time>::min();
    auto ordered = true;
    while (cursor->next(packet)) {
      ++packets;
      bytes += packet.data.size();
      ordered = ordered && packet.pts > previous && packet.data.size() % (2 * track.channels) == 0;
      previous = packet.pts;
    }
    // A second of sound at its rate, as the clip's pictures last, in a few dozen chunks at most.
    auto seconds = static_cast<double>(bytes) / (2.0 * track.channels * track.rate);
    expect(packets > 0 && packets < 200 && ordered && seconds > 0.5 && seconds < 3,
           "QuickTime's PCM was not read in chunks of whole frames");
  }
}

// Tracks Matroska carries as Video for Windows and the Audio Compression Manager did, and its own
// PCM, as mkvmerge writes them.
void windowsTracks() {
  using desktop::media::Codec;
  Written written(true);
  mkvmuxer::Segment segment;
  segment.Init(&written);
  auto video = segment.AddVideoTrack(320, 240, 0);
  auto dolby = segment.AddAudioTrack(48000, 6, 0);
  auto pcm = segment.AddAudioTrack(44100, 2, 0);
  // A BITMAPINFOHEADER naming Xvid, then two bytes the codec is configured with.
  std::vector<uint8_t> bitmap(42, 0);
  bitmap[0] = 40;
  bitmap[4] = 320 & 0xff;
  bitmap[5] = 320 >> 8;
  bitmap[8] = 240;
  bitmap[12] = 1;
  bitmap[14] = 24;
  std::memcpy(bitmap.data() + 16, "XVID", 4);
  bitmap[40] = 0xb0;
  bitmap[41] = 0x01;
  auto *videoTrack = segment.GetTrackByNumber(video);
  videoTrack->set_codec_id("V_MS/VFW/FOURCC");
  videoTrack->SetCodecPrivate(bitmap.data(), bitmap.size());
  // A WAVEFORMATEX naming AC-3, with nothing after it.
  std::vector<uint8_t> wave(18, 0);
  wave[0] = 0x00;
  wave[1] = 0x20;
  wave[2] = 6;
  wave[4] = 48000 & 0xff;
  wave[5] = (48000 >> 8) & 0xff;
  wave[12] = 0x00;
  wave[13] = 0x06;
  auto *dolbyTrack = segment.GetTrackByNumber(dolby);
  dolbyTrack->set_codec_id("A_MS/ACM");
  dolbyTrack->SetCodecPrivate(wave.data(), wave.size());
  auto *pcmTrack = static_cast<mkvmuxer::AudioTrack *>(segment.GetTrackByNumber(pcm));
  pcmTrack->set_codec_id("A_PCM/INT/BIG");
  pcmTrack->set_bit_depth(24);
  std::vector<uint8_t> frame(100, 0);
  segment.AddFrame(frame.data(), frame.size(), video, 0, true);
  segment.AddFrame(frame.data(), frame.size(), dolby, 0, true);
  segment.AddFrame(frame.data(), frame.size(), pcm, 0, true);
  segment.Finalize();
  auto container = desktop::media::open(desktop::media::fromMemory(std::move(written.bytes)));
  expect(container && container->tracks.size() == 3, "Windows' tracks in Matroska were not read");
  if (!container || container->tracks.size() != 3) {
    return;
  }
  const auto &picture = container->tracks[0];
  expect(picture.video && picture.codec == Codec::kMpeg4Part2 && picture.tag == 0x58564944 &&
             picture.config == std::vector<uint8_t>{0xb0, 0x01},
         "a Video for Windows track's FourCC and configuration were not read");
  const auto &sound = container->tracks[1];
  expect(!sound.video && sound.codec == Codec::kAc3 && sound.tag == 0x2000 &&
             sound.blockAlign == 0x600 && sound.config.empty(),
         "an Audio Compression Manager track's format was not read");
  const auto &samples = container->tracks[2];
  expect(samples.codec == Codec::kPcm && samples.bigEndian && samples.bits == 24,
         "Matroska's big-endian PCM was not described");
}

// A picture of gray, with a white top left quarter, drawn turned a quarter clockwise: the white
// goes to the top right.
void drawing() {
  constexpr uint32_t kWidth = 8, kHeight = 4;
  std::vector<uint8_t> luma(kWidth * kHeight, 128), chroma(kWidth * kHeight / 4, 128);
  for (uint32_t y = 0; y < kHeight / 2; ++y) {
    for (uint32_t x = 0; x < kWidth / 2; ++x) {
      luma[y * kWidth + x] = 235;
    }
  }
  desktop::media::Picture picture;
  picture.width = kWidth;
  picture.height = kHeight;
  picture.planes[0] = luma.data();
  picture.planes[1] = chroma.data();
  picture.planes[2] = chroma.data();
  picture.strides[0] = kWidth;
  picture.strides[1] = picture.strides[2] = kWidth / 2;
  picture.color.matrix = 1;

  std::vector<uint32_t> upright(kWidth * kHeight);
  desktop::media::draw(picture, 0, upright.data(), kWidth, kHeight, kWidth * 4);
  auto white = [](uint32_t pixel) { return (pixel & 0xff) > 0xf0 && (pixel >> 24) == 0xff; };
  auto gray = [](uint32_t pixel) {
    auto red = (pixel >> 16) & 0xff;
    return red > 0x70 && red < 0x90 && (pixel >> 24) == 0xff;
  };
  expect(white(upright[0]) && gray(upright[kWidth - 1]) && gray(upright[kWidth * kHeight - 1]),
         "a picture was not drawn as it is");

  std::vector<uint32_t> turned(kWidth * kHeight);
  desktop::media::draw(picture, 90, turned.data(), kHeight, kWidth, kHeight * 4);
  expect(white(turned[kHeight - 1]) && gray(turned[0]) && gray(turned[kHeight * kWidth - 1]),
         "a picture turned a quarter did not have its top left at the top right");

  // Half the size: each pixel the average of the two by two it covers, so the white quarter is
  // the first two pixels of the first row.
  std::vector<uint32_t> half(kWidth / 2 * kHeight / 2);
  desktop::media::draw(picture, 0, half.data(), kWidth / 2, kHeight / 2, kWidth / 2 * 4);
  expect(white(half[0]) && white(half[1]) && gray(half[2]) && gray(half[kWidth / 2]),
         "a picture made smaller lost its corner");
}

// Every gray of 8 and of 10 bits, in both ranges, drawn as the nearest color to it, by the path for
// 4:2:0 at its own size and by the one for the rest.
void nearestColors() {
  using desktop::media::Picture;
  auto drawn = [](int bits, bool fullRange, Picture::Chroma chroma) {
    auto count = 1u << bits;
    std::vector<uint16_t> luma(count * 2), neutral(count * 2, static_cast<uint16_t>(count / 2));
    for (uint32_t at = 0; at < count * 2; ++at) {
      luma[at] = static_cast<uint16_t>(at % count);
    }
    std::vector<uint8_t> narrowLuma(luma.begin(), luma.end()),
        narrowNeutral(neutral.begin(), neutral.end());
    auto wide = bits > 8;
    Picture picture;
    picture.width = count;
    picture.height = 2;
    picture.depth = static_cast<uint8_t>(bits);
    picture.chroma = chroma;
    picture.color.matrix = 9;
    picture.color.fullRange = fullRange;
    for (int plane = 0; plane < 3; ++plane) {
      auto &deep = plane ? neutral : luma;
      auto &bytes = plane ? narrowNeutral : narrowLuma;
      picture.planes[plane] = wide ? reinterpret_cast<const uint8_t *>(deep.data()) : bytes.data();
      picture.strides[plane] = count * (wide ? 2 : 1);
    }
    std::vector<uint32_t> pixels(count * 2);
    desktop::media::draw(picture, 0, pixels.data(), count, 2, count * 4);
    for (uint32_t at = 0; at < count; ++at) {
      auto scale = 1 << (bits - 8);
      auto exact = fullRange ? at * 255.0 / (count - 1)
                             : std::clamp((at - 16.0 * scale) * 255 / (219 * scale), 0.0, 255.0);
      for (int shift = 0; shift < 24; shift += 8) {
        if (std::abs(((pixels[at] >> shift) & 0xff) - exact) > 0.52) {
          return false;
        }
      }
    }
    return true;
  };
  for (auto bits : {8, 10}) {
    for (auto fullRange : {false, true}) {
      expect(drawn(bits, fullRange, Picture::Chroma::kHalf420) &&
                 drawn(bits, fullRange, Picture::Chroma::kFull444),
             "a gray was not drawn as the nearest color");
    }
  }
}

// A 4:2:0 picture's samples copied as a surface takes them: its luma as it is, and its chroma
// interleaved, blue then red, in a byte each for 8 bits (NV12) and in the highest 10 of 16 for 10
// (P010), for a picture of odd size, whose chroma rounds up.
void copyingSamples() {
  constexpr uint32_t kWidth = 5, kHeight = 3, kChromaWidth = 3, kChromaHeight = 2;
  std::vector<uint8_t> luma(kWidth * kHeight), blue(kChromaWidth * kChromaHeight),
      red(kChromaWidth * kChromaHeight);
  for (size_t at = 0; at < luma.size(); ++at) {
    luma[at] = static_cast<uint8_t>(at + 1);
  }
  for (size_t at = 0; at < blue.size(); ++at) {
    blue[at] = static_cast<uint8_t>(100 + at);
    red[at] = static_cast<uint8_t>(200 + at);
  }
  desktop::media::Picture picture;
  picture.width = kWidth;
  picture.height = kHeight;
  picture.planes[0] = luma.data();
  picture.planes[1] = blue.data();
  picture.planes[2] = red.data();
  picture.strides[0] = kWidth;
  picture.strides[1] = picture.strides[2] = kChromaWidth;
  std::vector<uint8_t> lumaOut(8 * kHeight, 0xee), chromaOut(8 * kChromaHeight, 0xee);
  auto copied = desktop::media::copySamples(picture, lumaOut.data(), 8, chromaOut.data(), 8);
  auto right = copied;
  for (uint32_t y = 0; right && y < kHeight; ++y) {
    for (uint32_t x = 0; right && x < kWidth; ++x) {
      right = lumaOut[y * 8 + x] == luma[y * kWidth + x];
    }
  }
  for (uint32_t y = 0; right && y < kChromaHeight; ++y) {
    for (uint32_t x = 0; right && x < kChromaWidth; ++x) {
      right = chromaOut[y * 8 + 2 * x] == blue[y * kChromaWidth + x] &&
              chromaOut[y * 8 + 2 * x + 1] == red[y * kChromaWidth + x];
    }
  }
  expect(right, "a picture's 8-bit samples were not copied as NV12 holds them");

  std::vector<uint16_t> deepLuma(luma.begin(), luma.end()), deepBlue(blue.begin(), blue.end()),
      deepRed(red.begin(), red.end());
  for (auto *plane : {&deepLuma, &deepBlue, &deepRed}) {
    for (auto &sample : *plane) {
      sample = static_cast<uint16_t>(sample * 4 + 1);
    }
  }
  picture.depth = 10;
  picture.planes[0] = reinterpret_cast<const uint8_t *>(deepLuma.data());
  picture.planes[1] = reinterpret_cast<const uint8_t *>(deepBlue.data());
  picture.planes[2] = reinterpret_cast<const uint8_t *>(deepRed.data());
  picture.strides[0] = kWidth * 2;
  picture.strides[1] = picture.strides[2] = kChromaWidth * 2;
  std::vector<uint16_t> lumaDeep(8 * kHeight), chromaDeep(8 * kChromaHeight);
  copied = desktop::media::copySamples(picture, reinterpret_cast<uint8_t *>(lumaDeep.data()), 16,
                                       reinterpret_cast<uint8_t *>(chromaDeep.data()), 16);
  right = copied;
  for (uint32_t y = 0; right && y < kHeight; ++y) {
    for (uint32_t x = 0; right && x < kWidth; ++x) {
      right = lumaDeep[y * 8 + x] == static_cast<uint16_t>(deepLuma[y * kWidth + x] << 6);
    }
  }
  for (uint32_t y = 0; right && y < kChromaHeight; ++y) {
    for (uint32_t x = 0; right && x < kChromaWidth; ++x) {
      right =
          chromaDeep[y * 8 + 2 * x] == static_cast<uint16_t>(deepBlue[y * kChromaWidth + x] << 6) &&
          chromaDeep[y * 8 + 2 * x + 1] ==
              static_cast<uint16_t>(deepRed[y * kChromaWidth + x] << 6);
    }
  }
  expect(right, "a picture's 10-bit samples were not copied as P010 holds them");

  picture.chroma = desktop::media::Picture::Chroma::kHalf422;
  expect(!desktop::media::copySamples(picture, reinterpret_cast<uint8_t *>(lumaDeep.data()), 16,
                                      reinterpret_cast<uint8_t *>(chromaDeep.data()), 16),
         "a 4:2:2 picture's samples were copied as 4:2:0's");
}

// A picture large enough to be drawn in bands on several threads, its luma rising down it, drawn
// many times on two threads at once, as two films' decoding threads may: each drawing has every
// band drawn, the same as the others, and lighter down the picture.
void bandedDrawing() {
  constexpr uint32_t kWidth = 1024, kHeight = 576;
  std::vector<uint8_t> luma(kWidth * kHeight), chroma(kWidth * kHeight / 4, 128);
  for (uint32_t y = 0; y < kHeight; ++y) {
    for (uint32_t x = 0; x < kWidth; ++x) {
      luma[y * kWidth + x] = static_cast<uint8_t>(16 + y * 219 / kHeight);
    }
  }
  desktop::media::Picture picture;
  picture.width = kWidth;
  picture.height = kHeight;
  picture.planes[0] = luma.data();
  picture.planes[1] = chroma.data();
  picture.planes[2] = chroma.data();
  picture.strides[0] = kWidth;
  picture.strides[1] = picture.strides[2] = kWidth / 2;
  picture.color.matrix = 1;

  std::vector<uint32_t> first(kWidth * kHeight);
  desktop::media::draw(picture, 0, first.data(), kWidth, kHeight, kWidth * 4);
  auto rising = true;
  for (uint32_t y = 1; y < kHeight && rising; ++y) {
    rising = (first[y * kWidth] & 0xff) >= (first[(y - 1) * kWidth] & 0xff) &&
             first[y * kWidth + kWidth - 1] == first[y * kWidth];
  }
  expect(rising && (first[0] >> 24) == 0xff && (first.back() & 0xff) > 0xf0,
         "a large picture was not drawn whole");

  bool same[2] = {true, true};
  auto drawing = [&](int which) {
    for (int times = 0; times < 20; ++times) {
      std::vector<uint32_t> drawn(kWidth * kHeight);
      desktop::media::draw(picture, 0, drawn.data(), kWidth, kHeight, kWidth * 4);
      same[which] = same[which] && drawn == first;
    }
  };
  std::thread other(drawing, 1);
  drawing(0);
  other.join();
  expect(same[0] && same[1], "a large picture drawn on two threads at once came out differently");
}
// A source of `size` bytes, byte n being n % 251, that records how far into it has been read and
// fails reads that touch [failFrom, failTo).
class Pattern : public desktop::media::Source {
public:
  explicit Pattern(uint64_t size) : size_(size) {}
  uint64_t length() const override { return size_; }
  bool read(uint64_t offset, void *into, size_t size) const override {
    if (offset > size_ || size > size_ - offset || (offset < failTo && offset + size > failFrom)) {
      return false;
    }
    auto *bytes = static_cast<uint8_t *>(into);
    for (size_t at = 0; at < size; ++at) {
      bytes[at] = static_cast<uint8_t>((offset + at) % 251);
    }
    auto end = offset + size;
    for (auto seen = furthest.load(); seen < end && !furthest.compare_exchange_weak(seen, end);) {
    }
    return true;
  }
  mutable std::atomic<uint64_t> furthest{0};
  std::atomic<uint64_t> failFrom{0}, failTo{0};

private:
  uint64_t size_;
};

bool patterned(const std::vector<uint8_t> &bytes, uint64_t offset) {
  for (size_t at = 0; at < bytes.size(); ++at) {
    if (bytes[at] != (offset + at) % 251) {
      return false;
    }
  }
  return true;
}

// A source read ahead: reads in small pieces come back as the source has them, it is read ahead of
// them up to its window and no further, two readers far apart are each read ahead of, and a part
// of the source that cannot be read fails the reads that reach it without holding up the rest.
void readingAhead() {
  constexpr uint64_t kSize = 16 * 1024 * 1024, kWindow = 2 * 1024 * 1024;
  auto source = std::make_shared<Pattern>(kSize);
  auto ahead = desktop::media::readAhead(source);
  expect(ahead && ahead->length() == kSize, "a source read ahead did not keep its length");
  if (!ahead) {
    return;
  }

  // Without a window, reads go straight through.
  std::vector<uint8_t> piece(1000);
  expect(ahead->read(5000, piece.data(), piece.size()) && patterned(piece, 5000) &&
             source->furthest == 6000,
         "a source with no window read ahead");

  ahead->window(kWindow);
  auto right = true;
  for (uint64_t at = 0; at < 64 * 1024 && right; at += piece.size()) {
    right = ahead->read(at, piece.data(), piece.size()) && patterned(piece, at);
  }
  auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (source->furthest < 64 * 1024 + kWindow - 256 * 1024 &&
         std::chrono::steady_clock::now() < until) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  expect(right, "reads of a source read ahead did not hold its bytes");
  expect(source->furthest >= 64 * 1024 + kWindow - 256 * 1024 &&
             source->furthest <= 64 * 1024 + kWindow + 256 * 1024,
         "a source was not read ahead as far as its window, or was read further");

  // Two readers, as a film's pictures and sound, far apart and at once.
  bool readers[2] = {true, true};
  auto reading = [&](int which) {
    std::vector<uint8_t> bytes(4096 + which * 333);
    uint64_t from = which ? kSize / 2 : 1024 * 1024;
    for (uint64_t at = from; at < from + 3 * 1024 * 1024 && readers[which]; at += bytes.size()) {
      readers[which] = ahead->read(at, bytes.data(), bytes.size()) && patterned(bytes, at);
    }
  };
  std::thread other(reading, 1);
  reading(0);
  other.join();
  expect(readers[0] && readers[1], "two readers of a source read ahead read the wrong bytes");

  // Failing reads, past what either reader was read ahead to: those reaching the part that fails
  // fail, and those either side of it read.
  constexpr uint64_t kFails = 14 * 1024 * 1024 + 512 * 1024;
  source->failFrom = kFails + 100;
  source->failTo = kFails + 200;
  std::vector<uint8_t> before(4096), failing(4096), after(4096);
  expect(ahead->read(kFails - 8192, before.data(), before.size()) &&
             patterned(before, kFails - 8192),
         "a read before a part that fails failed");
  expect(!ahead->read(kFails, failing.data(), failing.size()),
         "a read of a part of the source that fails did not fail");
  expect(ahead->read(kFails + 1024 * 1024, after.data(), after.size()) &&
             patterned(after, kFails + 1024 * 1024),
         "a read past a part that fails failed");
}
} // namespace

int main() {
  mp4();
  matroska();
  colors();
  manyClusters();
  adts();
  vocabulary();
  identification();
  namedCodecs();
  windowsTracks();
  drawing();
  nearestColors();
  bandedDrawing();
  copyingSamples();
  readingAhead();
  return failures ? 1 : 0;
}
