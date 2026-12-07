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
#include <media/streams.h>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The system's media engine: containers read into streams of packets, and decoders turning the
// packets into pictures and samples. Previewer, which alone parses media files, plays them with it.
// The types and interfaces it shares with media extensions are in <media/streams.h>. See
// library/media/README.md.
namespace desktop::media {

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

// How much of the start of a file identify() looks at.
inline constexpr size_t kIdentifiedHead = 4096;

// The registry's media type of the container the start of a file, `head`, holds, one of
// kContainerTypes, or "" for none the system knows: what makes a file a film or recording rather
// than a picture or text to read whole, and which media extension reads it where open() does not.
// Looks at up to kIdentifiedHead bytes.
std::string_view identify(std::span<const uint8_t> head);

// The container `source` holds, or null for one in no format this reads: MP4 and QuickTime
// (ISO/IEC 14496-12, fragmented or not), Matroska and WebM, and AAC in ADTS.
std::unique_ptr<Container> open(std::shared_ptr<Source> source);

// Where a picture's samples lie in the GPU's memory, in bytes: luma `stride` bytes a row from
// `offset`, and chroma `chromaStride` bytes a row from `chromaOffset`, the samples copySamples()
// copies, each plane tiled as the DRM format modifier `modifier` says, zero for linear. The chroma
// lies in the memory `chromaMemory` stands for, a descriptor the caller closes, where the driver
// gives it apart from the luma's, as it may even for the same memory, and in the luma's for -1.
struct SampleLayout {
  uint32_t offset = 0;
  uint32_t stride = 0;
  uint32_t chromaOffset = 0;
  uint32_t chromaStride = 0;
  int chromaMemory = -1;
  uint64_t modifier = 0;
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

// A decoder for `track`'s pictures, or null for a codec the system does not decode: H.264, HEVC,
// VP8, VP9 and AV1.
// `threads` is how many it may decode with.
std::unique_ptr<VideoDecoder> openVideo(const Track &track, unsigned threads = 1);

// A decoder for `track`'s pictures on the GPU, through VA-API, or null where there is none to use:
// no GPU with a VA-API driver this program may open, or a codec it does not decode there, which
// may be learned only from the stream, so a decoder can fail on its first packets too. H.264, HEVC,
// VP9 and AV1, on a GPU that decodes them. Opening one loads the driver and makes a GPU context,
// which lasts as long as the decoder. See library/media/README.md#decoding-on-the-gpu.
std::unique_ptr<VideoDecoder> openHardwareVideo(const Track &track);

// A decoder for `track`'s samples, or null for a codec the system does not decode here: AAC, Opus,
// Vorbis, PCM, MP3 and MP2, FLAC and Apple Lossless.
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
