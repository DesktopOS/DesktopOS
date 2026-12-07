// Chromium's FFmpegGlue, for its tests: opens a file with the media engine's reader
// (media/ffmpeg/ffmpeg_common.h).
#pragma once
#include <media/ffmpeg/ffmpeg_common.h>
#include <media/filters/in_memory_url_protocol.h>

namespace media {
class FFmpegGlue {
public:
  explicit FFmpegGlue(InMemoryUrlProtocol *protocol) : protocol_(protocol) {}
  [[nodiscard]] bool OpenContext() {
    namespace engine = desktop::media;
    context_.container = engine::open(engine::fromMemory(protocol_->contents()));
    if (!context_.container) {
      return false;
    }
    const auto &tracks = context_.container->tracks;
    for (size_t index = 0; index < tracks.size(); ++index) {
      context_.cursors.push_back(context_.container->cursor(index));
      context_.parameters.push_back(
          {.codec_type = tracks[index].video ? AVMEDIA_TYPE_VIDEO : AVMEDIA_TYPE_AUDIO,
           .codec_id =
               tracks[index].codec == engine::Codec::kAv1 ? AV_CODEC_ID_AV1 : AV_CODEC_ID_NONE});
    }
    for (auto &parameters : context_.parameters) {
      context_.streams.push_back({.codecpar = &parameters});
    }
    for (auto &stream : context_.streams) {
      context_.pointers.push_back(&stream);
    }
    return true;
  }
  AVFormatContext *format_context() { return &context_; }

private:
  InMemoryUrlProtocol *protocol_;
  AVFormatContext context_;
};
} // namespace media
