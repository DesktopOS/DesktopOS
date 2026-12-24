/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Streams of sound and video: what reads and decodes them
 *   Desktop Libraries
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// What the system's media engine and a media extension share: the codecs and containers the system
// has names for, a container's tracks and packets, decoded pictures, and the interfaces readers and
// decoders implement. The engine's own functions are in <media/media.h>; an extension implements
// these interfaces for <media/extension.h>. See library/media/README.md.
namespace desktop::media {

// Times are in microseconds from the start of the presentation.
using Time = int64_t;

// The codecs the system has a name for, whether or not it decodes them itself. An extension can
// decode only these (library/media/extensions.md).
enum class Codec : uint8_t {
  kUnknown,
  kH264,
  kHevc,
  kVp8,
  kVp9,
  kAv1,
  kAac,
  kOpus,
  kVorbis,
  kMp3,
  kFlac,

  kMpeg1Video,
  kMpeg2Video,
  kMpeg4Part2,
  kMsMpeg4v1,
  kMsMpeg4v2,
  kMsMpeg4v3,
  kH263,
  kSorensonSpark,
  kVp6,
  kWmv1,
  kWmv2,
  kWmv3,
  kVc1,
  kTheora,
  kMjpeg,
  kProRes,
  kDnxhd,
  kDv,
  kRawVideo,

  kAc3,
  kEac3,
  kDts,
  kTrueHd,
  kMp2,
  kAlac,
  kPcm,
  kAdpcmMs,
  kAdpcmIma,
  kWma1,
  kWma2,
  kWmaPro,
  kWmaLossless,
  kAmrNb,
  kAmrWb,
  kApe,
  kWavPack,
};

struct CodecName {
  Codec codec;
  // What a media extension's manifest names it by, and what a person knows it by.
  std::string_view name;
  const char *shown;
};

inline constexpr CodecName kCodecNames[] = {
    {Codec::kH264, "h264", "H.264"},
    {Codec::kHevc, "hevc", "HEVC"},
    {Codec::kVp8, "vp8", "VP8"},
    {Codec::kVp9, "vp9", "VP9"},
    {Codec::kAv1, "av1", "AV1"},
    {Codec::kAac, "aac", "AAC"},
    {Codec::kOpus, "opus", "Opus"},
    {Codec::kVorbis, "vorbis", "Vorbis"},
    {Codec::kMp3, "mp3", "MP3"},
    {Codec::kFlac, "flac", "FLAC"},
    {Codec::kMpeg1Video, "mpeg1-video", "MPEG-1"},
    {Codec::kMpeg2Video, "mpeg2-video", "MPEG-2"},
    {Codec::kMpeg4Part2, "mpeg4-part2", "MPEG-4 Part 2"},
    {Codec::kMsMpeg4v1, "msmpeg4v1", "Microsoft MPEG-4 v1"},
    {Codec::kMsMpeg4v2, "msmpeg4v2", "Microsoft MPEG-4 v2"},
    {Codec::kMsMpeg4v3, "msmpeg4v3", "Microsoft MPEG-4 v3"},
    {Codec::kH263, "h263", "H.263"},
    {Codec::kSorensonSpark, "sorenson-spark", "Sorenson Spark"},
    {Codec::kVp6, "vp6", "VP6"},
    {Codec::kWmv1, "wmv1", "WMV 7"},
    {Codec::kWmv2, "wmv2", "WMV 8"},
    {Codec::kWmv3, "wmv3", "WMV 9"},
    {Codec::kVc1, "vc1", "VC-1"},
    {Codec::kTheora, "theora", "Theora"},
    {Codec::kMjpeg, "mjpeg", "Motion JPEG"},
    {Codec::kProRes, "prores", "ProRes"},
    {Codec::kDnxhd, "dnxhd", "DNxHD"},
    {Codec::kDv, "dv", "DV"},
    {Codec::kRawVideo, "raw-video", "Uncompressed video"},
    {Codec::kAc3, "ac3", "AC-3"},
    {Codec::kEac3, "eac3", "E-AC-3"},
    {Codec::kDts, "dts", "DTS"},
    {Codec::kTrueHd, "truehd", "TrueHD"},
    {Codec::kMp2, "mp2", "MP2"},
    {Codec::kAlac, "alac", "Apple Lossless"},
    {Codec::kPcm, "pcm", "PCM"},
    {Codec::kAdpcmMs, "adpcm-ms", "Microsoft ADPCM"},
    {Codec::kAdpcmIma, "adpcm-ima", "IMA ADPCM"},
    {Codec::kWma1, "wma1", "WMA 1"},
    {Codec::kWma2, "wma2", "WMA 2"},
    {Codec::kWmaPro, "wma-pro", "WMA Pro"},
    {Codec::kWmaLossless, "wma-lossless", "WMA Lossless"},
    {Codec::kAmrNb, "amr-nb", "AMR"},
    {Codec::kAmrWb, "amr-wb", "AMR-WB"},
    {Codec::kApe, "ape", "Monkey's Audio"},
    {Codec::kWavPack, "wavpack", "WavPack"},
};

// The name a person knows a codec by, such as "H.264", or "" for kUnknown.
inline const char *nameOf(Codec codec) {
  for (const auto &each : kCodecNames) {
    if (each.codec == codec) {
      return each.shown;
    }
  }
  return "";
}

// The codec a manifest names, such as "ac3", or kUnknown.
inline Codec codecNamed(std::string_view name) {
  for (const auto &each : kCodecNames) {
    if (each.name == name) {
      return each.codec;
    }
  }
  return Codec::kUnknown;
}

// The name a manifest gives a codec, or "" for kUnknown.
inline std::string_view manifestNameOf(Codec codec) {
  for (const auto &each : kCodecNames) {
    if (each.codec == codec) {
      return each.name;
    }
  }
  return {};
}

struct ContainerType {
  // The registry's media type, and what a person knows the format by.
  std::string_view type;
  const char *shown;
};

// The containers the system tells apart by their first bytes (media::identify), each a media type
// of the system's registry (library/applications/types.json), whether the engine reads it or not.
// An extension can read only these.
inline constexpr ContainerType kContainerTypes[] = {
    {"video/mp4", "MP4"},
    {"video/quicktime", "QuickTime"},
    {"video/x-matroska", "Matroska"},
    {"video/webm", "WebM"},
    {"audio/aac", "AAC"},
    {"video/x-msvideo", "AVI"},
    {"video/x-ms-asf", "Windows Media"},
    {"video/x-flv", "Flash video"},
    {"video/mp2t", "MPEG transport stream"},
    {"video/mpeg", "MPEG program stream"},
    {"video/ogg", "Ogg"},
    {"audio/ac3", "AC-3"},
    {"audio/eac3", "E-AC-3"},
    {"audio/vnd.dts", "DTS"},
    {"audio/x-ape", "Monkey's Audio"},
    {"audio/x-wavpack", "WavPack"},
    {"audio/amr", "AMR"},
};

inline bool isContainerType(std::string_view type) {
  for (const auto &each : kContainerTypes) {
    if (each.type == type) {
      return true;
    }
  }
  return false;
}

// What a person knows the container of `type` by, such as "AVI", or "" for none of kContainerTypes.
inline const char *shownNameOf(std::string_view type) {
  for (const auto &each : kContainerTypes) {
    if (each.type == type) {
      return each.shown;
    }
  }
  return "";
}

// Where a container reads from: a file, or bytes in memory. Reads may come from several threads at
// once.
class Source {
public:
  virtual ~Source() = default;
  virtual uint64_t length() const = 0;
  // Exactly `size` bytes at `offset` into `into`, or false.
  virtual bool read(uint64_t offset, void *into, size_t size) const = 0;
};

// What a picture's samples are, each part as ISO/IEC 23091-2 (ITU-T H.273) numbers it, 2 where
// nothing says: the primaries (1 is BT.709's, 9 BT.2020's, 12 Display P3's), the transfer function
// (16 is PQ and 18 HLG, and the rest are an ordinary display's), and the matrix they are made into
// red, green and blue by (1 is BT.709's, 6 BT.601's, 9 BT.2020's); whether they use the full range
// of values; and the brightest there is, in cd/m², 0 where nothing says.
struct Color {
  static constexpr uint8_t kUnsaid = 2;
  static constexpr uint8_t kPq = 16, kHlg = 18;
  uint8_t primaries = kUnsaid;
  uint8_t transfer = kUnsaid;
  uint8_t matrix = kUnsaid;
  bool fullRange = false;
  uint16_t peak = 0;

  bool hdr() const { return transfer == kPq || transfer == kHlg; }

  // This, with what it does not say as `other` says it. The range goes with the matrix.
  Color over(const Color &other) const {
    auto both = *this;
    if (matrix == kUnsaid) {
      both.matrix = other.matrix;
      both.fullRange = other.fullRange;
    }
    if (primaries == kUnsaid) {
      both.primaries = other.primaries;
    }
    if (transfer == kUnsaid) {
      both.transfer = other.transfer;
    }
    if (peak == 0) {
      both.peak = other.peak;
    }
    return both;
  }

  // The peak a stream's or container's metadata gives: the brightest its pictures get, its maximum
  // content light level, or else what the display it was mastered on does, each 0 where it is not
  // said, and none past the 10000 cd/m² PQ holds.
  static uint16_t peakOf(double contentLight, double mastering) {
    for (auto light : {contentLight, mastering}) {
      if (light >= 1 && light <= 10000) {
        return static_cast<uint16_t>(light);
      }
    }
    return 0;
  }
  bool operator==(const Color &) const = default;
};

// One stream of a container.
//
// `config` is what the decoder is configured with, as MP4 and Matroska carry it, so that a decoder
// takes a track from any reader alike:
// - H.264 and HEVC: a decoder configuration record, each packet's units after their lengths; or
//   none, each packet's units after start codes, with the parameter sets among them, as MPEG
//   transport streams and AVI carry them.
// - AAC: an audio specific config, each packet a raw frame (no ADTS header).
// - Opus: an identification header; Vorbis and Theora: the three headers, laced as Matroska laces
//   them; FLAC: the stream's metadata blocks after "fLaC".
// - MPEG-4 Part 2: its decoder specific information (the visual object sequence and object layer
//   headers), or none with them in the stream.
// - Apple Lossless: its 24-byte ALACSpecificConfig.
// - A codec a BITMAPINFOHEADER or WAVEFORMATEX names (WMV, VC-1, WMA, ADPCM, Microsoft's
//   MPEG-4s): the bytes after that header, with the FourCC or format tag in `tag`.
// - Most others need none.
struct Track {
  bool video = false;
  Codec codec = Codec::kUnknown;
  std::vector<uint8_t> config;

  // The container's own code for the codec, where it has one, which some decoders use to tell
  // variants apart: an MP4 sample entry's type or a BITMAPINFOHEADER's FourCC, with its first
  // character in the highest byte (so "XVID" is 0x58564944), or a WAVEFORMATEX's format tag.
  uint32_t tag = 0;

  // A picture's size as it is stored, and the turn, clockwise in degrees (0, 90, 180 or 270), that
  // shows it upright.
  uint32_t width = 0, height = 0;
  int rotation = 0;
  // What its samples are, as the container says.
  Color color;

  // Sound's rate and channels, as the container says them.
  uint32_t rate = 0, channels = 0;
  // The bits of each sample of PCM or ADPCM sound, or of each pixel of uncompressed video; whether
  // PCM's are big-endian rather than little, and floating point rather than integers.
  uint16_t bits = 0;
  bool bigEndian = false, floating = false;
  // The bytes a block of sound takes, and the bits a second the container says it carries, which
  // WMA's and ADPCM's decoders need.
  uint32_t blockAlign = 0, bitRate = 0;

  // How long it lasts, or 0 when the container does not say.
  Time duration = 0;
  // Samples at the start of a sound that come before the presentation does, such as an AAC
  // encoder's priming, at `rate`.
  uint64_t delay = 0;
};

// A coded frame of one stream: its bytes, when it is presented, how long for, and whether decoding
// can begin with it.
struct Packet {
  std::vector<uint8_t> data;
  Time pts = 0, duration = 0;
  bool key = false;
};

// Reads one stream's packets in decoding order. Each track's cursors are independent of each other
// and of other tracks', so a sound and a picture can be read on different threads. A cursor reads
// through its container, which outlives it.
class Cursor {
public:
  virtual ~Cursor() = default;
  // The next packet, or false at the end.
  virtual bool next(Packet &packet) = 0;
  // Goes to the last packet decoding can begin with that is presented no later than `time`, or the
  // first, and answers when that one is presented.
  virtual Time seek(Time time) = 0;
};

// What a container's tags say of it, and the picture it carries, encoded as the file holds it.
struct Tags {
  std::string title, artist, album;
  std::vector<uint8_t> picture;
};

class Container {
public:
  virtual ~Container() = default;
  virtual std::unique_ptr<Cursor> cursor(size_t track) = 0;

  // The container format, as a person names it, such as "MP4".
  std::string format;
  std::vector<Track> tracks;
  Tags tags;
  Time duration = 0;
};

// A picture a GPU decoded, which stays on the GPU until it is drawn (<media/media.h>).
class Frame;

// A decoded picture, valid until the decoder that gave it is next used: planes of 8-bit samples,
// or of 16-bit ones holding `depth` bits, with chroma at half the width and height for 4:2:0, half
// the width for 4:2:2, or the full size for 4:4:4. A picture a GPU decoded has no planes, only its
// `frame`.
struct Picture {
  enum class Chroma : uint8_t { kGray, kHalf420, kHalf422, kFull444 };
  Time pts = 0;
  uint32_t width = 0, height = 0;
  uint8_t depth = 8;
  Chroma chroma = Chroma::kHalf420;
  const uint8_t *planes[3] = {};
  size_t strides[3] = {};
  Color color;
  const Frame *frame = nullptr;
};

class VideoDecoder {
public:
  virtual ~VideoDecoder() = default;
  // Decodes `packet`; false when it could not be, which leaves the decoder usable.
  virtual bool send(const Packet &packet) = 0;
  // A picture decoding has finished, in presentation order, or false when there is none yet.
  virtual bool receive(Picture &picture) = 0;
  // Gives the pictures it held back for reordering to receive(), as a stream ends.
  virtual void drain() = 0;
  // Forgets what it decoded, as a seek does: the next packet sent begins decoding again.
  virtual void reset() = 0;
  // Whether it holds part of the stream it cannot decode until pictures shared (shareSamples())
  // are let go, which it decodes as receive() is next called. Nothing may be sent meanwhile.
  virtual bool full() const { return false; }
};

class AudioDecoder {
public:
  virtual ~AudioDecoder() = default;
  // Appends what `packet` decodes to, interleaved 16-bit samples of `channels` channels, to `into`;
  // false when it could not be decoded.
  virtual bool decode(const Packet &packet, std::vector<int16_t> &into) = 0;
  // Forgets what it decoded, as a seek does.
  virtual void reset() = 0;

  // What it decodes to, which a decoder learns from the stream itself: an AAC stream may double
  // its rate with SBR. One or two channels, the front left and right of a stream with more.
  uint32_t rate = 0, channels = 0;
  // Samples at the start of the stream to drop, which the codec says come before the presentation.
  uint64_t delay = 0;
};
} // namespace desktop::media
