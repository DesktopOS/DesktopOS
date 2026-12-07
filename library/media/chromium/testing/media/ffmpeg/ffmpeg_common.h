// What Chromium's tests read WebM files with, which in Chromium is FFmpeg: its types and functions,
// as far as the tests use them, over the media engine's own reader (library/media/README.md), so
// the decoders are given the packets the engine gives them.
#pragma once
#include <base/containers/span.h>
#include <cstddef>
#include <cstdint>
#include <media/media.h>
#include <memory>
#include <vector>

enum AVMediaType { AVMEDIA_TYPE_VIDEO, AVMEDIA_TYPE_AUDIO };
enum AVCodecID { AV_CODEC_ID_NONE, AV_CODEC_ID_AV1 };

struct AVCodecParameters {
  AVMediaType codec_type;
  AVCodecID codec_id;
};

struct AVStream {
  AVCodecParameters *codecpar;
};

struct AVPacket {
  desktop::media::Packet packet;
  int stream_index = -1;
};

// A file open, with its streams, each read to its end before the next.
struct AVFormatContext {
  std::unique_ptr<desktop::media::Container> container;
  std::vector<std::unique_ptr<desktop::media::Cursor>> cursors;
  std::vector<AVCodecParameters> parameters;
  std::vector<AVStream> streams;
  std::vector<AVStream *> pointers;
  size_t reading = 0;
};

// Negative at the end of the file.
inline int av_read_frame(AVFormatContext *context, AVPacket *packet) {
  for (; context->reading < context->cursors.size(); ++context->reading) {
    if (context->cursors[context->reading]->next(packet->packet)) {
      packet->stream_index = static_cast<int>(context->reading);
      return 0;
    }
  }
  return -1;
}
inline void av_packet_unref(AVPacket *packet) { *packet = AVPacket(); }

namespace media {
inline base::span<AVStream *> AVFormatContextToSpan(AVFormatContext *context) {
  return context->pointers;
}
inline base::span<const uint8_t> AVPacketData(const AVPacket &packet) { return packet.packet.data; }
} // namespace media
