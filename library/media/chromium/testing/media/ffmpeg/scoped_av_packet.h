// Chromium's ScopedAVPacket, for its tests: a packet, freed with it.
#pragma once
#include <media/ffmpeg/ffmpeg_common.h>
#include <memory>

namespace media {
class ScopedAVPacket {
public:
  static ScopedAVPacket Allocate() { return ScopedAVPacket(); }
  AVPacket *get() const { return packet_.get(); }
  AVPacket *operator->() const { return packet_.get(); }
  AVPacket &operator*() const { return *packet_; }

private:
  std::unique_ptr<AVPacket> packet_ = std::make_unique<AVPacket>();
};
} // namespace media
