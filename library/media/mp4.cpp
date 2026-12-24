#include "bytes.h"
#include "reader.h"
#include <algorithm>
#include <cstring>
#include <limits>
#include <map>
#include <media/media.h>
#include <optional>

// MP4 and QuickTime files, ISO/IEC 14496-12's boxes, read into a table of each track's samples:
// where each is, how long, when it is decoded and presented, and whether decoding can begin with
// it. A fragmented file's fragments are read as it is opened, so its samples are in the same table.
// See library/media/README.md#containers.
namespace desktop::media {
namespace {

// The most a movie box, or a fragment's, may hold, and the most samples a track may have: far more
// than a film's, and little enough to keep a file made to claim more from taking all of the memory
// its reader may have.
constexpr uint64_t kLargestHeader = 64ull << 20;
constexpr size_t kMostSamples = 16u << 20;

struct Sample {
  uint64_t offset = 0;
  uint32_t size = 0;
  // When it is decoded, in the track's timescale, and how much later it is presented.
  int64_t dts = 0;
  int32_t offsetToPresentation = 0;
  bool key = true;
};

// What a fragment's track does not say of each sample, from the movie's track extends box.
struct Defaults {
  uint32_t duration = 0, size = 0, flags = 0;
};

struct Parsed {
  Track track;
  uint32_t id = 0;
  uint32_t timescale = 0;
  uint32_t handler = 0;
  uint32_t sampleEntry = 0;
  std::vector<Sample> samples;
  // Media time the presentation starts at, in the track's timescale, and how long the presentation
  // waits before it, in microseconds: the edit list's first edit and the empty ones before it.
  int64_t editStart = 0;
  Time editDelay = 0;
  // Where the next fragment's samples are decoded from, when its fragment does not say.
  int64_t nextDts = 0;
  Defaults defaults;
  // For PCM, the bytes each of its frames (a sample of every channel) takes: its samples are each a
  // frame, which are read a chunk at a time instead.
  uint32_t frameBytes = 0;
};

// A box's type and where its contents are, within what was read.
struct Box {
  uint32_t type = 0;
  std::span<const uint8_t> contents;
};

// The boxes `bytes` holds, one after another, stopping at one that does not fit.
std::vector<Box> boxesIn(std::span<const uint8_t> bytes) {
  std::vector<Box> boxes;
  size_t at = 0;
  while (bytes.size() - at >= 8) {
    Bytes header(bytes.subspan(at));
    uint64_t size = header.u32();
    auto type = header.u32();
    size_t headerSize = 8;
    if (size == 1) {
      size = header.u64();
      headerSize = 16;
    } else if (size == 0) {
      size = bytes.size() - at;
    }
    if (header.failed() || size < headerSize || size > bytes.size() - at) {
      break;
    }
    boxes.push_back({type, bytes.subspan(at + headerSize, static_cast<size_t>(size) - headerSize)});
    at += static_cast<size_t>(size);
  }
  return boxes;
}

// The first box of `type` among `boxes`.
std::optional<Box> find(const std::vector<Box> &boxes, uint32_t type) {
  for (const auto &box : boxes) {
    if (box.type == type) {
      return box;
    }
  }
  return std::nullopt;
}

std::optional<Box> child(std::span<const uint8_t> contents, uint32_t type) {
  return find(boxesIn(contents), type);
}

// A full box's contents after its version and flags.
std::span<const uint8_t> afterVersion(std::span<const uint8_t> contents) {
  return contents.size() >= 4 ? contents.subspan(4) : std::span<const uint8_t>();
}

Time toTime(int64_t value, uint32_t timescale) {
  if (timescale == 0) {
    return 0;
  }
  // In two parts, so a long film's times in a fine timescale do not overflow.
  return (value / timescale) * 1000000 + (value % timescale) * 1000000 / timescale;
}

// The turn a track header's matrix makes, clockwise in degrees, as it maps a stored picture's
// point (x, y) to (a x + c y, b x + d y): a quarter turn clockwise has b = 1 and c = -1.
int rotationOf(int32_t a, int32_t b, int32_t c, int32_t d) {
  constexpr int32_t kOne = 0x10000;
  if (a == 0 && b == kOne && c == -kOne && d == 0) {
    return 90;
  }
  if (a == -kOne && b == 0 && c == 0 && d == -kOne) {
    return 180;
  }
  if (a == 0 && b == -kOne && c == kOne && d == 0) {
    return 270;
  }
  return 0;
}

void parseTrackHeader(std::span<const uint8_t> contents, Parsed &parsed) {
  Bytes header(contents);
  auto version = header.u8();
  header.skip(3);
  header.skip(version == 1 ? 16 : 8);
  parsed.id = header.u32();
  header.skip(4);
  header.skip(version == 1 ? 8 : 4);
  header.skip(8 + 2 + 2 + 2 + 2);
  auto a = header.s32();
  auto b = header.s32();
  header.skip(4);
  auto c = header.s32();
  auto d = header.s32();
  if (!header.failed()) {
    parsed.track.rotation = rotationOf(a, b, c, d);
  }
}

void parseEdits(std::span<const uint8_t> contents, uint32_t movieTimescale, Parsed &parsed) {
  Bytes edits(contents);
  auto version = edits.u8();
  edits.skip(3);
  auto count = edits.u32();
  for (uint32_t index = 0; index < count && !edits.failed(); ++index) {
    auto duration = version == 1 ? edits.s64() : static_cast<int64_t>(edits.u32());
    auto mediaTime = version == 1 ? edits.s64() : static_cast<int64_t>(edits.s32());
    edits.skip(4);
    if (edits.failed()) {
      break;
    }
    if (mediaTime == -1) {
      parsed.editDelay += toTime(duration, movieTimescale);
      continue;
    }
    parsed.editStart = mediaTime;
    break;
  }
}

// An Opus specific box made into the identification header Opus decoders read, which carries the
// same fields in little-endian order.
std::vector<uint8_t> opusHead(std::span<const uint8_t> contents) {
  Bytes box(contents);
  box.skip(1);
  auto channels = box.u8();
  auto preSkip = box.u16();
  auto rate = box.u32();
  auto gain = box.u16();
  auto family = box.u8();
  if (box.failed()) {
    return {};
  }
  std::vector<uint8_t> head{'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, channels};
  head.push_back(static_cast<uint8_t>(preSkip));
  head.push_back(static_cast<uint8_t>(preSkip >> 8));
  for (int shift = 0; shift < 32; shift += 8) {
    head.push_back(static_cast<uint8_t>(rate >> shift));
  }
  head.push_back(static_cast<uint8_t>(gain));
  head.push_back(static_cast<uint8_t>(gain >> 8));
  head.push_back(family);
  if (family != 0) {
    auto rest = box.bytes(2u + channels);
    head.insert(head.end(), rest.begin(), rest.end());
  }
  return head;
}

// The decoder specific information an elementary stream descriptor carries, and the codec its
// object type names.
void parseDescriptor(std::span<const uint8_t> contents, Track &track) {
  Bytes descriptors(afterVersion(contents));
  auto length = [&descriptors] {
    uint32_t value = 0;
    for (int index = 0; index < 4; ++index) {
      auto byte = descriptors.u8();
      value = (value << 7) | (byte & 0x7f);
      if (!(byte & 0x80)) {
        break;
      }
    }
    return value;
  };
  while (descriptors.left() > 0 && !descriptors.failed()) {
    auto tag = descriptors.u8();
    auto size = length();
    if (tag == 3) {
      // An elementary stream descriptor: its identifier and flags, then the descriptors in it.
      auto flags = (descriptors.skip(2), descriptors.u8());
      if (flags & 0x80) {
        descriptors.skip(2);
      }
      if (flags & 0x40) {
        descriptors.skip(descriptors.u8());
      }
      if (flags & 0x20) {
        descriptors.skip(2);
      }
    } else if (tag == 4) {
      auto objectType = descriptors.u8();
      descriptors.skip(12);
      if (objectType == 0x40 || objectType == 0x66 || objectType == 0x67 || objectType == 0x68) {
        track.codec = Codec::kAac;
      } else if (objectType == 0x69 || objectType == 0x6b) {
        track.codec = Codec::kMp3;
      } else if (objectType == 0x20) {
        track.codec = Codec::kMpeg4Part2;
      } else if (objectType >= 0x60 && objectType <= 0x65) {
        track.codec = Codec::kMpeg2Video;
      } else if (objectType == 0x6a) {
        track.codec = Codec::kMpeg1Video;
      }
    } else if (tag == 5) {
      auto specific = descriptors.bytes(size);
      track.config.assign(specific.begin(), specific.end());
      return;
    } else {
      descriptors.skip(size);
    }
  }
}

// What a visual sample entry's boxes say its samples are: its colour information, or for VP9, whose
// stream says less, its configuration; and the content's light level and mastering display.
Color colorOf(const std::vector<Box> &boxes, Codec codec) {
  Color said;
  if (auto information = find(boxes, fourcc("colr"))) {
    Bytes fields(information->contents);
    auto type = fields.u32();
    if (type == fourcc("nclx") || type == fourcc("nclc")) {
      auto primaries = fields.u16(), transfer = fields.u16(), matrix = fields.u16();
      auto full = type == fourcc("nclx") ? (fields.u8() & 0x80) != 0 : false;
      if (!fields.failed() && primaries < 256 && transfer < 256 && matrix < 256) {
        said = {static_cast<uint8_t>(primaries), static_cast<uint8_t>(transfer),
                static_cast<uint8_t>(matrix), full};
      }
    }
  }
  if (auto configuration = find(boxes, fourcc("vpcC")); configuration && codec == Codec::kVp9) {
    Bytes fields(afterVersion(configuration->contents));
    fields.skip(2);
    auto full = (fields.u8() & 1) != 0;
    auto primaries = fields.u8(), transfer = fields.u8(), matrix = fields.u8();
    if (!fields.failed()) {
      said = said.over({primaries, transfer, matrix, full});
    }
  }
  double contentLight = 0, mastering = 0;
  if (auto level = find(boxes, fourcc("clli"))) {
    contentLight = Bytes(level->contents).u16();
  }
  if (auto display = find(boxes, fourcc("mdcv"))) {
    // After its primaries and white, in units of 0.0001 cd/m².
    Bytes fields(display->contents);
    fields.skip(16);
    mastering = fields.u32() / 10000.0;
  }
  said.peak = Color::peakOf(contentLight, mastering);
  return said;
}

// What a visual sample entry's type names, of those carrying nothing more to configure a decoder.
Codec visualCodecOf(uint32_t type) {
  switch (type) {
  case fourcc("s263"):
  case fourcc("h263"):
    return Codec::kH263;
  case fourcc("apch"):
  case fourcc("apcn"):
  case fourcc("apcs"):
  case fourcc("apco"):
  case fourcc("ap4h"):
  case fourcc("ap4x"):
    return Codec::kProRes;
  case fourcc("jpeg"):
  case fourcc("mjpa"):
    return Codec::kMjpeg;
  case fourcc("AVdn"):
  case fourcc("AVdh"):
    return Codec::kDnxhd;
  case fourcc("dvc "):
  case fourcc("dvcp"):
  case fourcc("dvpp"):
  case fourcc("dv5n"):
  case fourcc("dv5p"):
  case fourcc("dvh2"):
  case fourcc("dvh3"):
  case fourcc("dvh5"):
  case fourcc("dvh6"):
  case fourcc("dvhq"):
  case fourcc("dvhp"):
    return Codec::kDv;
  default:
    return Codec::kUnknown;
  }
}

// What a sound sample entry's type names, of those carrying nothing more to configure a decoder.
Codec soundCodecOf(uint32_t type) {
  switch (type) {
  case fourcc("ac-3"):
    return Codec::kAc3;
  case fourcc("ec-3"):
    return Codec::kEac3;
  case fourcc("dtsc"):
  case fourcc("dtsh"):
  case fourcc("dtsl"):
  case fourcc("dtse"):
    return Codec::kDts;
  case fourcc("mlpa"):
    return Codec::kTrueHd;
  case fourcc("samr"):
    return Codec::kAmrNb;
  case fourcc("sawb"):
    return Codec::kAmrWb;
  case fourcc("sowt"):
  case fourcc("twos"):
  case fourcc("in24"):
  case fourcc("in32"):
  case fourcc("fl32"):
  case fourcc("fl64"):
  case fourcc("raw "):
  case fourcc("NONE"):
  case fourcc("lpcm"):
  case fourcc("ipcm"):
  case fourcc("fpcm"):
    return Codec::kPcm;
  default:
    return Codec::kUnknown;
  }
}

// How a PCM sound's samples are laid out, which QuickTime says by its entry's type, an endianness
// box and version 2's flags, and ISO/IEC 23003-5 by a PCM configuration box; and the bytes each
// frame takes.
void describePcm(uint32_t type, const std::vector<Box> &boxes, uint32_t lpcmFlags,
                 uint32_t frameBytes, Parsed &parsed) {
  auto &track = parsed.track;
  // QuickTime's are big-endian but where an endianness box says otherwise.
  auto little = false;
  if (auto endianness = find(boxes, fourcc("enda")); endianness && !endianness->contents.empty()) {
    little = endianness->contents.back() != 0;
  }
  switch (type) {
  case fourcc("sowt"):
    little = true;
    break;
  case fourcc("in24"):
    track.bits = 24;
    break;
  case fourcc("in32"):
    track.bits = 32;
    break;
  case fourcc("fl32"):
    track.bits = 32;
    track.floating = true;
    break;
  case fourcc("fl64"):
    track.bits = 64;
    track.floating = true;
    break;
  case fourcc("raw "):
    track.bits = 8;
    break;
  case fourcc("lpcm"):
    track.floating = (lpcmFlags & 0x1) != 0;
    little = (lpcmFlags & 0x2) == 0;
    break;
  case fourcc("ipcm"):
  case fourcc("fpcm"):
    if (auto configured = find(boxes, fourcc("pcmC")); configured) {
      Bytes fields(afterVersion(configured->contents));
      auto flags = fields.u8();
      auto bits = fields.u8();
      if (!fields.failed()) {
        little = (flags & 0x1) != 0;
        track.bits = bits;
      }
    }
    track.floating = type == fourcc("fpcm");
    break;
  default:
    break;
  }
  track.bigEndian = !little;
  if (frameBytes == 0 && track.bits % 8 == 0) {
    frameBytes = track.channels * track.bits / 8;
  }
  parsed.frameBytes = frameBytes;
}

void parseSampleEntry(std::span<const uint8_t> contents, Parsed &parsed) {
  auto entries = boxesIn(afterVersion(contents).size() >= 4 ? afterVersion(contents).subspan(4)
                                                            : std::span<const uint8_t>());
  if (entries.empty()) {
    return;
  }
  auto &entry = entries.front();
  auto &track = parsed.track;
  parsed.sampleEntry = entry.type;
  track.tag = entry.type;
  Bytes fields(entry.contents);
  if (parsed.handler == fourcc("vide")) {
    track.video = true;
    fields.skip(6 + 2 + 2 + 2 + 12);
    track.width = fields.u16();
    track.height = fields.u16();
    fields.skip(4 + 4 + 4 + 2 + 32 + 2 + 2);
    if (fields.failed()) {
      return;
    }
    auto boxes = boxesIn(fields.rest());
    auto configured = [&](uint32_t type, Codec codec) {
      if (auto box = find(boxes, type)) {
        track.codec = codec;
        track.config.assign(box->contents.begin(), box->contents.end());
      }
    };
    switch (entry.type) {
    case fourcc("avc1"):
    case fourcc("avc3"):
      track.codec = Codec::kH264;
      configured(fourcc("avcC"), Codec::kH264);
      break;
    case fourcc("hvc1"):
    case fourcc("hev1"):
      track.codec = Codec::kHevc;
      configured(fourcc("hvcC"), Codec::kHevc);
      break;
    case fourcc("av01"):
      track.codec = Codec::kAv1;
      configured(fourcc("av1C"), Codec::kAv1);
      break;
    case fourcc("vp08"):
      track.codec = Codec::kVp8;
      break;
    case fourcc("vp09"):
      track.codec = Codec::kVp9;
      configured(fourcc("vpcC"), Codec::kVp9);
      break;
    case fourcc("mp4v"):
      if (auto descriptor = find(boxes, fourcc("esds"))) {
        parseDescriptor(descriptor->contents, track);
      }
      break;
    default:
      track.codec = visualCodecOf(entry.type);
      break;
    }
    track.color = colorOf(boxes, track.codec);
    return;
  }
  if (parsed.handler != fourcc("soun")) {
    return;
  }
  // A sound sample entry, which QuickTime's versions 1 and 2 extend.
  fields.skip(6 + 2);
  auto version = fields.u16();
  fields.skip(2 + 4);
  track.channels = fields.u16();
  track.bits = fields.u16();
  fields.skip(2 + 2);
  track.rate = fields.u32() >> 16;
  // Version 2's description of linear PCM: its bits, whether floating point and big-endian.
  uint32_t lpcmFlags = 0;
  // Version 1's bytes for each frame, which an uncompressed sound's samples are.
  uint32_t frameBytes = 0;
  if (version == 1) {
    fields.skip(4 + 4);
    frameBytes = fields.u32();
    fields.skip(4);
  } else if (version == 2) {
    fields.skip(4);
    auto rate = fields.u64();
    double asDouble = 0;
    std::memcpy(&asDouble, &rate, sizeof(asDouble));
    track.rate = asDouble > 0 && asDouble < 1e6 ? static_cast<uint32_t>(asDouble) : 0;
    track.channels = fields.u32();
    fields.skip(4);
    track.bits = static_cast<uint16_t>(std::min<uint32_t>(fields.u32(), 64));
    lpcmFlags = fields.u32();
    frameBytes = fields.u32();
    fields.skip(4);
  }
  if (fields.failed()) {
    return;
  }
  auto boxes = boxesIn(fields.rest());
  // QuickTime keeps the descriptor in a wave box.
  if (auto wave = find(boxes, fourcc("wave"))) {
    auto inner = boxesIn(wave->contents);
    boxes.insert(boxes.end(), inner.begin(), inner.end());
  }
  switch (entry.type) {
  case fourcc("mp4a"):
    if (auto descriptor = find(boxes, fourcc("esds"))) {
      parseDescriptor(descriptor->contents, track);
    }
    break;
  case fourcc("Opus"):
    track.codec = Codec::kOpus;
    if (auto specific = find(boxes, fourcc("dOps"))) {
      track.config = opusHead(specific->contents);
      track.rate = 48000;
    }
    break;
  case fourcc("fLaC"):
    track.codec = Codec::kFlac;
    break;
  case fourcc(".mp3"):
    track.codec = Codec::kMp3;
    break;
  case fourcc("alac"):
    // Its configuration is the ALACSpecificConfig in a full box of the same name.
    track.codec = Codec::kAlac;
    if (auto specific = find(boxes, fourcc("alac")); specific && specific->contents.size() >= 28) {
      auto config = specific->contents.subspan(4, 24);
      track.config.assign(config.begin(), config.end());
    }
    break;
  default:
    track.codec = soundCodecOf(entry.type);
    break;
  }
  if (track.codec == Codec::kFlac) {
    // Its metadata blocks, after the marker a FLAC stream begins with.
    if (auto specific = find(boxes, fourcc("dfLa")); specific && specific->contents.size() > 4) {
      track.config = {'f', 'L', 'a', 'C'};
      auto blocks = specific->contents.subspan(4);
      track.config.insert(track.config.end(), blocks.begin(), blocks.end());
    }
  }
  if (track.codec == Codec::kPcm) {
    describePcm(entry.type, boxes, lpcmFlags, frameBytes, parsed);
  }
}

// A run of chunks holding the same number of samples, from the sample-to-chunk table.
struct Run {
  uint32_t firstChunk = 0, samples = 0;
};

// The samples of an uncompressed sound, one for each chunk of its `count` frames
// (Parsed::frameBytes), decoded when its first frame is.
bool chunkSamples(const std::vector<Box> &boxes, const std::vector<uint64_t> &chunks,
                  const std::vector<Run> &runs, uint32_t count, Parsed &parsed,
                  uint64_t fileLength) {
  auto &samples = parsed.samples;
  // The frame each chunk begins with.
  std::vector<uint64_t> firsts;
  uint64_t frame = 0;
  for (size_t run = 0; run < runs.size() && frame < count; ++run) {
    if (runs[run].firstChunk == 0 || runs[run].samples == 0) {
      return false;
    }
    auto last = run + 1 < runs.size() ? runs[run + 1].firstChunk - 1 : chunks.size();
    for (size_t chunk = runs[run].firstChunk - 1;
         chunk < last && chunk < chunks.size() && frame < count; ++chunk) {
      auto frames = std::min<uint64_t>(runs[run].samples, count - frame);
      auto size = frames * parsed.frameBytes;
      if (chunks[chunk] > fileLength || size > fileLength - chunks[chunk] ||
          size > std::numeric_limits<uint32_t>::max()) {
        return false;
      }
      samples.push_back({chunks[chunk], static_cast<uint32_t>(size)});
      firsts.push_back(frame);
      frame += frames;
    }
  }
  // Each chunk is decoded when its first frame is, from the time-to-sample table.
  if (auto box = find(boxes, fourcc("stts"))) {
    Bytes table(afterVersion(box->contents));
    auto entries = table.u32();
    size_t chunk = 0;
    uint64_t at = 0;
    int64_t dts = 0;
    for (uint32_t entry = 0; entry < entries && !table.failed(); ++entry) {
      auto times = table.u32();
      auto delta = table.u32();
      for (; chunk < firsts.size() && firsts[chunk] < at + times; ++chunk) {
        samples[chunk].dts = dts + static_cast<int64_t>((firsts[chunk] - at) * delta);
      }
      at += times;
      dts += static_cast<int64_t>(times) * delta;
    }
    for (; chunk < samples.size(); ++chunk) {
      samples[chunk].dts = dts;
    }
    parsed.nextDts = dts;
  }
  return true;
}

// The sample table: where each sample is, its size, when it is decoded and presented, and which
// begin decoding.
bool parseSamples(std::span<const uint8_t> contents, Parsed &parsed, uint64_t fileLength) {
  auto boxes = boxesIn(contents);
  if (auto description = find(boxes, fourcc("stsd"))) {
    parseSampleEntry(description->contents, parsed);
  }

  std::vector<uint32_t> sizes;
  uint32_t fixedSize = 0;
  uint32_t count = 0;
  // PCM's samples are its frames, each a sample of every channel, far too many to be packets, so
  // each chunk of them is one.
  auto chunked = false;
  if (auto box = find(boxes, fourcc("stsz"))) {
    Bytes table(afterVersion(box->contents));
    fixedSize = table.u32();
    count = table.u32();
    chunked = parsed.frameBytes != 0 && fixedSize != 0;
    if (count > kMostSamples && !chunked) {
      return false;
    }
    if (fixedSize == 0) {
      sizes.resize(count);
      for (auto &size : sizes) {
        size = table.u32();
      }
    }
    if (table.failed()) {
      return false;
    }
  } else if (auto compact = find(boxes, fourcc("stz2"))) {
    Bytes table(afterVersion(compact->contents));
    table.skip(3);
    auto field = table.u8();
    count = table.u32();
    if (count > kMostSamples || (field != 4 && field != 8 && field != 16)) {
      return false;
    }
    sizes.resize(count);
    for (uint32_t index = 0; index < count; ++index) {
      if (field == 16) {
        sizes[index] = table.u16();
      } else if (field == 8) {
        sizes[index] = table.u8();
      } else {
        if (index % 2 == 0) {
          auto pair = table.u8();
          sizes[index] = pair >> 4;
          if (index + 1 < count) {
            sizes[index + 1] = pair & 0xf;
          }
        }
      }
    }
    if (table.failed()) {
      return false;
    }
  }
  if (count == 0) {
    return true;
  }

  std::vector<uint64_t> chunks;
  if (auto box = find(boxes, fourcc("stco"))) {
    Bytes table(afterVersion(box->contents));
    auto chunkCount = table.u32();
    if (chunkCount > kMostSamples) {
      return false;
    }
    chunks.resize(chunkCount);
    for (auto &offset : chunks) {
      offset = table.u32();
    }
  } else if (auto wide = find(boxes, fourcc("co64"))) {
    Bytes table(afterVersion(wide->contents));
    auto chunkCount = table.u32();
    if (chunkCount > kMostSamples) {
      return false;
    }
    chunks.resize(chunkCount);
    for (auto &offset : chunks) {
      offset = table.u64();
    }
  }

  std::vector<Run> runs;
  if (auto box = find(boxes, fourcc("stsc"))) {
    Bytes table(afterVersion(box->contents));
    auto runCount = table.u32();
    for (uint32_t index = 0; index < runCount && !table.failed(); ++index) {
      Run run{table.u32(), table.u32()};
      table.skip(4);
      runs.push_back(run);
    }
  }

  auto &samples = parsed.samples;
  if (chunked) {
    return chunkSamples(boxes, chunks, runs, count, parsed, fileLength);
  }
  samples.resize(count);
  // Each chunk's samples follow each other from where the chunk is.
  size_t sample = 0;
  for (size_t run = 0; run < runs.size() && sample < count; ++run) {
    if (runs[run].firstChunk == 0 || runs[run].samples == 0) {
      return false;
    }
    auto last = run + 1 < runs.size() ? runs[run + 1].firstChunk - 1 : chunks.size();
    for (size_t chunk = runs[run].firstChunk - 1; chunk < last && chunk < chunks.size(); ++chunk) {
      auto offset = chunks[chunk];
      for (uint32_t index = 0; index < runs[run].samples && sample < count; ++index, ++sample) {
        auto size = fixedSize ? fixedSize : sizes[sample];
        samples[sample].offset = offset;
        samples[sample].size = size;
        offset += size;
      }
    }
  }
  samples.resize(sample);
  for (const auto &each : samples) {
    if (each.offset > fileLength || each.size > fileLength - each.offset) {
      return false;
    }
  }

  // Decoding times from the time-to-sample table, and presentation from the composition offsets.
  if (auto box = find(boxes, fourcc("stts"))) {
    Bytes table(afterVersion(box->contents));
    auto entries = table.u32();
    size_t at = 0;
    int64_t dts = 0;
    for (uint32_t entry = 0; entry < entries && !table.failed(); ++entry) {
      auto times = table.u32();
      auto delta = table.u32();
      for (uint32_t index = 0; index < times && at < samples.size(); ++index) {
        samples[at++].dts = dts;
        dts += delta;
      }
    }
    for (; at < samples.size(); ++at) {
      samples[at].dts = dts;
    }
    parsed.nextDts = dts;
  }
  if (auto box = find(boxes, fourcc("ctts"))) {
    Bytes table(afterVersion(box->contents));
    auto entries = table.u32();
    size_t at = 0;
    for (uint32_t entry = 0; entry < entries && !table.failed(); ++entry) {
      auto times = table.u32();
      auto offset = table.s32();
      for (uint32_t index = 0; index < times && at < samples.size(); ++index) {
        samples[at++].offsetToPresentation = offset;
      }
    }
  }
  // Without a sync sample table, decoding can begin with any sample.
  if (auto box = find(boxes, fourcc("stss"))) {
    for (auto &each : samples) {
      each.key = false;
    }
    Bytes table(afterVersion(box->contents));
    auto entries = table.u32();
    for (uint32_t entry = 0; entry < entries && !table.failed(); ++entry) {
      auto number = table.u32();
      if (number >= 1 && number <= samples.size()) {
        samples[number - 1].key = true;
      }
    }
  }
  return true;
}

void parseTrack(std::span<const uint8_t> contents, uint32_t movieTimescale, uint64_t fileLength,
                std::vector<Parsed> &tracks) {
  Parsed parsed;
  auto boxes = boxesIn(contents);
  if (auto header = find(boxes, fourcc("tkhd"))) {
    parseTrackHeader(header->contents, parsed);
  }
  if (auto edits = find(boxes, fourcc("edts"))) {
    if (auto list = child(edits->contents, fourcc("elst"))) {
      parseEdits(list->contents, movieTimescale, parsed);
    }
  }
  auto media = find(boxes, fourcc("mdia"));
  if (!media) {
    return;
  }
  auto mediaBoxes = boxesIn(media->contents);
  if (auto header = find(mediaBoxes, fourcc("mdhd"))) {
    Bytes fields(header->contents);
    auto version = fields.u8();
    fields.skip(3 + (version == 1 ? 16 : 8));
    parsed.timescale = fields.u32();
    auto duration = version == 1 ? fields.u64() : fields.u32();
    if (!fields.failed() && duration != (version == 1 ? ~0ull : 0xffffffffull)) {
      parsed.track.duration = toTime(static_cast<int64_t>(duration), parsed.timescale);
    }
  }
  if (auto handler = find(mediaBoxes, fourcc("hdlr"))) {
    Bytes fields(handler->contents);
    fields.skip(8);
    parsed.handler = fields.u32();
  }
  if (parsed.timescale == 0) {
    return;
  }
  if (auto information = find(mediaBoxes, fourcc("minf"))) {
    if (auto table = child(information->contents, fourcc("stbl"))) {
      if (!parseSamples(table->contents, parsed, fileLength)) {
        return;
      }
    }
  }
  if (parsed.handler == fourcc("vide") || parsed.handler == fourcc("soun")) {
    tracks.push_back(std::move(parsed));
  }
}

// A tag's text or picture, from the data box an item list entry holds.
void parseTags(std::span<const uint8_t> contents, Tags &tags) {
  for (const auto &item : boxesIn(contents)) {
    auto data = child(item.contents, fourcc("data"));
    if (!data || data->contents.size() < 8) {
      continue;
    }
    auto value = data->contents.subspan(8);
    std::string text(value.begin(), value.end());
    switch (item.type) {
    case fourcc("\xa9nam"):
      tags.title = text;
      break;
    case fourcc("\xa9"
                "ART"):
      tags.artist = text;
      break;
    case fourcc("\xa9"
                "alb"):
      tags.album = text;
      break;
    case fourcc("covr"):
      tags.picture.assign(value.begin(), value.end());
      break;
    default:
      break;
    }
  }
}

// One fragment's samples, appended to their tracks' tables.
void parseFragment(std::span<const uint8_t> contents, uint64_t start, uint64_t fileLength,
                   std::vector<Parsed> &tracks) {
  for (const auto &fragment : boxesIn(contents)) {
    if (fragment.type != fourcc("traf")) {
      continue;
    }
    auto boxes = boxesIn(fragment.contents);
    auto header = find(boxes, fourcc("tfhd"));
    if (!header) {
      continue;
    }
    Bytes fields(header->contents);
    fields.skip(1);
    auto flags = fields.u24();
    auto id = fields.u32();
    auto found = std::find_if(tracks.begin(), tracks.end(),
                              [id](const Parsed &parsed) { return parsed.id == id; });
    if (found == tracks.end() || fields.failed()) {
      continue;
    }
    auto &parsed = *found;
    uint64_t base = start;
    if (flags & 0x1) {
      base = fields.u64();
    }
    if (flags & 0x2) {
      fields.skip(4);
    }
    auto defaults = parsed.defaults;
    if (flags & 0x8) {
      defaults.duration = fields.u32();
    }
    if (flags & 0x10) {
      defaults.size = fields.u32();
    }
    if (flags & 0x20) {
      defaults.flags = fields.u32();
    }
    if (auto time = find(boxes, fourcc("tfdt"))) {
      Bytes decode(time->contents);
      auto version = decode.u8();
      decode.skip(3);
      auto dts = version == 1 ? decode.s64() : static_cast<int64_t>(decode.u32());
      if (!decode.failed()) {
        parsed.nextDts = dts;
      }
    }
    // Each run's samples follow the previous run's when it does not say where it is.
    uint64_t next = base;
    for (const auto &run : boxes) {
      if (run.type != fourcc("trun")) {
        continue;
      }
      Bytes table(run.contents);
      table.skip(1);
      auto runFlags = table.u24();
      auto count = table.u32();
      uint64_t offset = next;
      if (runFlags & 0x1) {
        offset = base + static_cast<int64_t>(table.s32());
      }
      std::optional<uint32_t> firstFlags;
      if (runFlags & 0x4) {
        firstFlags = table.u32();
      }
      if (count > kMostSamples || parsed.samples.size() + count > kMostSamples) {
        return;
      }
      for (uint32_t index = 0; index < count && !table.failed(); ++index) {
        Sample sample;
        auto duration = runFlags & 0x100 ? table.u32() : defaults.duration;
        sample.size = runFlags & 0x200 ? table.u32() : defaults.size;
        auto sampleFlags = runFlags & 0x400             ? table.u32()
                           : (index == 0 && firstFlags) ? *firstFlags
                                                        : defaults.flags;
        if (runFlags & 0x800) {
          sample.offsetToPresentation = table.s32();
        }
        if (table.failed()) {
          break;
        }
        sample.offset = offset;
        sample.dts = parsed.nextDts;
        // A sample that does not begin decoding says so.
        sample.key = !(sampleFlags & 0x10000);
        offset += sample.size;
        parsed.nextDts += duration;
        if (sample.offset <= fileLength && sample.size <= fileLength - sample.offset) {
          parsed.samples.push_back(sample);
        }
      }
      next = offset;
    }
  }
}

class Mp4Cursor : public Cursor {
public:
  Mp4Cursor(std::shared_ptr<Source> source, const Parsed &parsed)
      : source_(std::move(source)), parsed_(parsed) {}

  bool next(Packet &packet) override {
    if (at_ >= parsed_.samples.size()) {
      return false;
    }
    const auto &sample = parsed_.samples[at_];
    packet.data.resize(sample.size);
    if (!source_->read(sample.offset, packet.data.data(), sample.size)) {
      return false;
    }
    packet.pts = presented(sample);
    auto end = at_ + 1 < parsed_.samples.size() ? parsed_.samples[at_ + 1].dts : parsed_.nextDts;
    packet.duration = toTime(std::max<int64_t>(0, end - sample.dts), parsed_.timescale);
    packet.key = sample.key;
    ++at_;
    return true;
  }

  Time seek(Time time) override {
    // The last sample decoding can begin with that is presented no later than `time`.
    size_t chosen = 0;
    bool found = false;
    for (size_t index = 0; index < parsed_.samples.size(); ++index) {
      const auto &sample = parsed_.samples[index];
      if (!sample.key) {
        continue;
      }
      if (presented(sample) > time && found) {
        break;
      }
      if (!found || presented(sample) <= time) {
        chosen = index;
        found = true;
      }
    }
    at_ = chosen;
    return parsed_.samples.empty() ? 0 : presented(parsed_.samples[chosen]);
  }

private:
  Time presented(const Sample &sample) const {
    return toTime(sample.dts + sample.offsetToPresentation - parsed_.editStart, parsed_.timescale) +
           parsed_.editDelay;
  }

  std::shared_ptr<Source> source_;
  const Parsed &parsed_;
  size_t at_ = 0;
};

class Mp4 : public Container {
public:
  explicit Mp4(std::shared_ptr<Source> source) : source_(std::move(source)) {}

  bool parse() {
    auto length = source_->length();
    uint64_t at = 0;
    uint32_t movieTimescale = 0;
    uint64_t movieDuration = 0;
    bool movie = false;
    // The top-level boxes, reading the movie and the fragments' headers and skipping the media.
    while (length - at >= 8) {
      uint8_t header[16];
      if (!source_->read(at, header, 8)) {
        break;
      }
      Bytes fields({header, 8});
      uint64_t size = fields.u32();
      auto type = fields.u32();
      uint64_t headerSize = 8;
      if (size == 1) {
        if (length - at < 16 || !source_->read(at + 8, header + 8, 8)) {
          break;
        }
        Bytes wide({header + 8, 8});
        size = wide.u64();
        headerSize = 16;
      } else if (size == 0) {
        size = length - at;
      }
      if (size < headerSize || size > length - at) {
        break;
      }
      if (type == fourcc("ftyp")) {
        uint8_t brand[4];
        if (source_->read(at + headerSize, brand, 4)) {
          major_ = Bytes({brand, 4}).u32();
        }
      } else if (type == fourcc("moov") || type == fourcc("moof")) {
        if (size - headerSize > kLargestHeader) {
          return false;
        }
        std::vector<uint8_t> contents(static_cast<size_t>(size - headerSize));
        if (!source_->read(at + headerSize, contents.data(), contents.size())) {
          return false;
        }
        if (type == fourcc("moov")) {
          movie = true;
          auto boxes = boxesIn(contents);
          if (auto header = find(boxes, fourcc("mvhd"))) {
            Bytes mvhd(header->contents);
            auto version = mvhd.u8();
            mvhd.skip(3 + (version == 1 ? 16 : 8));
            movieTimescale = mvhd.u32();
            movieDuration = version == 1 ? mvhd.u64() : mvhd.u32();
          }
          for (const auto &box : boxes) {
            if (box.type == fourcc("trak")) {
              parseTrack(box.contents, movieTimescale, length, parsed_);
            }
          }
          if (auto extends = find(boxes, fourcc("mvex"))) {
            for (const auto &box : boxesIn(extends->contents)) {
              if (box.type != fourcc("trex")) {
                continue;
              }
              Bytes trex(afterVersion(box.contents));
              auto id = trex.u32();
              trex.skip(4);
              Defaults defaults{trex.u32(), trex.u32(), trex.u32()};
              for (auto &parsed : parsed_) {
                if (parsed.id == id && !trex.failed()) {
                  parsed.defaults = defaults;
                }
              }
            }
          }
          if (auto data = find(boxes, fourcc("udta"))) {
            if (auto meta = child(data->contents, fourcc("meta"))) {
              if (auto list = child(afterVersion(meta->contents), fourcc("ilst"))) {
                parseTags(list->contents, tags);
              }
            }
          }
        } else if (movie) {
          parseFragment(contents, at, length, parsed_);
        }
      }
      at += size;
    }
    if (!movie) {
      return false;
    }

    format = major_ == fourcc("qt  ") ? "QuickTime" : "MP4";
    duration = movieTimescale ? toTime(static_cast<int64_t>(movieDuration), movieTimescale) : 0;
    for (auto &parsed : parsed_) {
      auto &track = parsed.track;
      // A fragmented file's movie says nothing of how long the fragments last.
      if (!parsed.samples.empty()) {
        auto last = toTime(parsed.nextDts - parsed.editStart, parsed.timescale) + parsed.editDelay;
        track.duration = std::max(track.duration, last);
      }
      if (!track.video && parsed.editStart > 0 && track.rate) {
        track.delay = static_cast<uint64_t>(parsed.editStart) * track.rate / parsed.timescale;
      }
      duration = std::max(duration, track.duration);
      tracks.push_back(track);
    }
    return true;
  }

  std::unique_ptr<Cursor> cursor(size_t track) override {
    if (track >= parsed_.size()) {
      return nullptr;
    }
    return std::make_unique<Mp4Cursor>(source_, parsed_[track]);
  }

private:
  std::shared_ptr<Source> source_;
  std::vector<Parsed> parsed_;
  uint32_t major_ = 0;
};
} // namespace

bool isMp4(std::span<const uint8_t> head) {
  if (head.size() < 12) {
    return false;
  }
  Bytes fields(head);
  fields.skip(4);
  auto type = fields.u32();
  auto brand = fields.u32();
  if (type == fourcc("ftyp")) {
    // Pictures kept in the same boxes are pictures.
    for (auto picture : {"avif", "avis", "heic", "heix", "heim", "heis", "hevc", "hevx", "mif1",
                         "msf1", "jpeg", "png "}) {
      if (brand == fourcc(picture)) {
        return false;
      }
    }
    return true;
  }
  return type == fourcc("moov") || type == fourcc("mdat") || type == fourcc("wide") ||
         type == fourcc("free");
}

std::unique_ptr<Container> openMp4(std::shared_ptr<Source> source) {
  auto container = std::make_unique<Mp4>(std::move(source));
  if (!container->parse()) {
    return nullptr;
  }
  return container;
}
} // namespace desktop::media
