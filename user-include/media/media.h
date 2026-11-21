/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Reading and decoding sound and video
 *   Desktop Libraries
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

// The system's media engine: containers read into streams of packets, and decoders turning the
// packets into pictures and samples. Previewer, which alone parses media files, plays them with it.
// See library/media/README.md.
namespace desktop::media {

// Times are in microseconds from the start of the presentation.
using Time = int64_t;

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
};

// The name a person knows a codec by, such as "H.264".
const char *nameOf(Codec codec);

// Where a container reads from: a file, or bytes in memory. Reads may come from several threads at
// once.
class Source {
public:
  virtual ~Source() = default;
  virtual uint64_t length() const = 0;
  // Exactly `size` bytes at `offset` into `into`, or false.
  virtual bool read(uint64_t offset, void *into, size_t size) const = 0;
};

// The file at `path`, read through its own descriptor, or null when it cannot be opened.
std::shared_ptr<Source> openFile(const char *path);
std::shared_ptr<Source> fromMemory(std::vector<uint8_t> bytes);

// A source read ahead of where it is read, on a thread of its own: up to window() bytes past each
// of the few places reading goes on are read meanwhile, in blocks, and a read is answered from them
// where it can be, so a disk or network that stalls holds reading up only once what was read
// ahead runs out. Reads nothing ahead until given a window. See README.md#reading-ahead.
class ReadAhead : public Source {
public:
  virtual void window(uint64_t bytes) = 0;
};

// `source` read ahead, or null when the thread could not be started.
std::shared_ptr<ReadAhead> readAhead(std::shared_ptr<Source> source);

// One stream of a container.
struct Track {
  bool video = false;
  Codec codec = Codec::kUnknown;
  // What the decoder is configured with, as the container carries it: an AVC or HEVC decoder
  // configuration record, an MPEG-4 audio specific config, an Opus identification header.
  std::vector<uint8_t> config;

  // A picture's size as it is stored, and the turn, clockwise in degrees (0, 90, 180 or 270), that
  // shows it upright.
  uint32_t width = 0, height = 0;
  int rotation = 0;
  // How its samples are made into colors, as ISO/IEC 23091-2 numbers them (1 is BT.709, 6 BT.601,
  // 9 BT.2020), 2 when the container does not say; and whether they use the full range of values.
  uint8_t matrix = 2;
  bool fullRange = false;

  // Sound's rate and channels, as the container says them.
  uint32_t rate = 0, channels = 0;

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

// Whether the start of a file, `head`, is a container this reads, so that it is not read whole as
// a picture or text first.
bool recognized(std::span<const uint8_t> head);

// The container `source` holds, or null for one in no format this reads: MP4 and QuickTime
// (ISO/IEC 14496-12, fragmented or not), Matroska and WebM, and AAC in ADTS.
std::unique_ptr<Container> open(std::shared_ptr<Source> source);

// Where a picture's samples lie in the GPU's memory, linear, in bytes: luma `stride` bytes a row
// from `offset`, and chroma `chromaStride` bytes a row from `chromaOffset`, laid out as
// copySamples() lays them out. The chroma lies in the memory `chromaMemory` stands for, a
// descriptor the caller closes, where the driver gives it apart from the luma's, as it may even
// for the same memory, and in the luma's for -1.
struct SampleLayout {
  uint32_t offset = 0;
  uint32_t stride = 0;
  uint32_t chromaOffset = 0;
  uint32_t chromaStride = 0;
  int chromaMemory = -1;
};

// A picture's samples in the memory a GPU decoded them into, finished, for a compositor to sample
// in place rather than have them copied out (shareSamples()). While it is held, the decoder decodes
// no other picture into that memory. Any thread may use and let go of it, and it may outlast the
// decoder.
class SharedSamples {
public:
  virtual ~SharedSamples() = default;
  // Stands for the memory, the same for every picture decoded into it, and expires once the memory
  // has gone: what memory a buffer attached for an earlier picture holds.
  virtual std::shared_ptr<const void> memory() const = 0;
  // A descriptor standing for the memory (libgpu's desktop_gpu_resource_export), the caller's to
  // close, with how the picture's samples lie in it; -1, with `why`, where they cannot be given so.
  virtual int exportMemory(SampleLayout &layout, std::string &why) const = 0;
  // Copies them out as copySamples() copies a picture's, for where they cannot be sampled in
  // place; false when the GPU could not give them.
  virtual bool copy(uint8_t *luma, size_t lumaStride, uint8_t *chroma,
                    size_t chromaStride) const = 0;
};

// A picture a GPU decoded, which stays on the GPU until it is drawn.
class Frame {
public:
  virtual ~Frame() = default;
  // Draws it as draw() draws a picture; false when the GPU could not.
  virtual bool draw(int rotation, uint32_t *into, uint32_t width, uint32_t height,
                    size_t rowBytes) const = 0;
  // Reads its samples back as copySamples() copies a picture's; false when the GPU could not.
  virtual bool copySamples(uint8_t *luma, size_t lumaStride, uint8_t *chroma,
                           size_t chromaStride) const = 0;
  // Its samples where the GPU decoded them, as shareSamples() gives them.
  virtual std::shared_ptr<const SharedSamples> share() const { return nullptr; }
};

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
  uint8_t matrix = 2;
  bool fullRange = false;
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

// A decoder for `track`'s pictures, or null for a codec the system does not decode: H.264, HEVC,
// VP8, VP9 and AV1.
// `threads` is how many it may decode with.
std::unique_ptr<VideoDecoder> openVideo(const Track &track, unsigned threads = 1);

// A decoder for `track`'s pictures on the GPU, through VA-API, or null where there is none to use:
// no GPU with a VA-API driver this program may open, or a codec it does not decode there, which
// may be learned only from the stream, so a decoder can fail on its first packets too. H.264, HEVC
// and VP9, on a GPU that decodes them. Opening one loads the driver and makes a GPU context, which
// lasts as long as the decoder. See library/media/README.md#decoding-on-the-gpu.
std::unique_ptr<VideoDecoder> openHardwareVideo(const Track &track);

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

// A decoder for `track`'s samples, or null for a codec the system does not decode here: AAC, Opus
// and Vorbis.
std::unique_ptr<AudioDecoder> openAudio(const Track &track);

// Copies a 4:2:0 picture's samples as they are, neither turned nor scaled, into a plane of luma,
// `picture.width` by `picture.height`, and one of chroma, half as wide and high, rounded up, each
// pair the blue difference then the red: a byte a sample for a picture of 8 bits, and for a deeper
// one two, little-endian, of which the `depth` highest bits hold it (NV12 and P010). A picture a
// GPU decoded is read back as it is. False for a picture of other chroma, or one the GPU could not
// give.
bool copySamples(const Picture &picture, uint8_t *luma, size_t lumaStride, uint8_t *chroma,
                 size_t chromaStride);

// A 4:2:0 picture's samples where a GPU decoded them, once decoding them has finished, for a
// compositor to sample in place (Window::attachSamples), with the picture's size, depth and colors;
// null for a picture decoded on the processor, or one the GPU cannot give so. Holding it keeps the
// decoder from decoding into its memory, so a decoder whose pictures are all held stops (full()).
std::shared_ptr<const SharedSamples> shareSamples(const Picture &picture);

// Draws `picture` into `into`, `width` by `height` 32-bit pixels in the system's order (Skia's N32)
// with `rowBytes` between rows, turned `rotation` degrees clockwise and scaled to fill them,
// converting its samples to sRGB's primaries and curve as BT.709 and BT.601 define them. A picture
// a GPU decoded is scaled and converted there; false when that failed.
bool draw(const Picture &picture, int rotation, uint32_t *into, uint32_t width, uint32_t height,
          size_t rowBytes);
} // namespace desktop::media
