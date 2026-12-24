#include "decoders.h"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <dav1d/dav1d.h>
#include <deque>
#include <media/media.h>
#include <utility>

// Decoding pictures on the processor: AV1 with dav1d here, H.264 and HEVC in avc.cpp and hevc.cpp,
// and VP8 and VP9 in vpx.cpp. See library/media/README.md#decoders.
namespace desktop::media {
namespace {

// AV1 through dav1d, whose pictures are reference counted: the one last given stays referenced
// until the next is asked for.
class Av1 : public VideoDecoder {
public:
  bool open(const Track &track, unsigned threads) {
    Dav1dSettings settings;
    dav1d_default_settings(&settings);
    // Several pictures in flight at once, as many as dav1d chooses for its threads, which large
    // pictures need to decode in time on a few cores; the first is given a few packets later.
    settings.n_threads = static_cast<int>(std::clamp(threads, 1u, 8u));
    settings.max_frame_delay = 0;
    settings.logger.callback = nullptr;
    color_ = track.color;
    return dav1d_open(&context_, &settings) == 0;
  }

  ~Av1() override {
    release();
    for (auto &picture : pending_) {
      dav1d_picture_unref(&picture);
    }
    if (context_) {
      dav1d_close(&context_);
    }
  }

  bool send(const Packet &packet) override {
    Dav1dData data{};
    auto *bytes = dav1d_data_create(&data, packet.data.size());
    if (!bytes) {
      return false;
    }
    std::memcpy(bytes, packet.data.data(), packet.data.size());
    data.m.timestamp = packet.pts;
    while (data.sz > 0) {
      auto result = dav1d_send_data(context_, &data);
      fresh_ = true;
      if (result == 0) {
        continue;
      }
      if (result != DAV1D_ERR(EAGAIN)) {
        dav1d_data_unref(&data);
        return false;
      }
      // A picture is taken first, to make room.
      if (!take()) {
        dav1d_data_unref(&data);
        return false;
      }
    }
    return true;
  }

  bool receive(Picture &picture) override {
    release();
    if (pending_.empty()) {
      if (draining_) {
        collect();
      } else {
        (void)take();
      }
    }
    if (pending_.empty()) {
      return false;
    }
    shown_ = pending_.front();
    pending_.pop_front();
    held_ = true;
    picture.pts = shown_.m.timestamp;
    picture.width = static_cast<uint32_t>(shown_.p.w);
    picture.height = static_cast<uint32_t>(shown_.p.h);
    picture.depth = static_cast<uint8_t>(shown_.p.bpc);
    switch (shown_.p.layout) {
    case DAV1D_PIXEL_LAYOUT_I400:
      picture.chroma = Picture::Chroma::kGray;
      break;
    case DAV1D_PIXEL_LAYOUT_I422:
      picture.chroma = Picture::Chroma::kHalf422;
      break;
    case DAV1D_PIXEL_LAYOUT_I444:
      picture.chroma = Picture::Chroma::kFull444;
      break;
    default:
      picture.chroma = Picture::Chroma::kHalf420;
      break;
    }
    for (int plane = 0; plane < 3; ++plane) {
      picture.planes[plane] = static_cast<const uint8_t *>(shown_.data[plane]);
      picture.strides[plane] = static_cast<size_t>(shown_.stride[plane == 0 ? 0 : 1]);
    }
    picture.color = color_;
    if (shown_.seq_hdr) {
      const auto &header = *shown_.seq_hdr;
      // The mastering display's light is in 256ths of a cd/m².
      auto peak = Color::peakOf(
          shown_.content_light ? shown_.content_light->max_content_light_level : 0,
          shown_.mastering_display ? shown_.mastering_display->max_luminance / 256.0 : 0);
      picture.color =
          color_.over({static_cast<uint8_t>(header.pri), static_cast<uint8_t>(header.trc),
                       static_cast<uint8_t>(header.mtrx), header.color_range != 0, peak});
    }
    return true;
  }

  void drain() override {
    draining_ = true;
    collect();
  }

  void reset() override {
    release();
    for (auto &picture : pending_) {
      dav1d_picture_unref(&picture);
    }
    pending_.clear();
    dav1d_flush(context_);
    fresh_ = draining_ = false;
  }

private:
  // A picture it has finished, if it has one, asked for once after each packet sent: with several
  // in flight, dav1d takes a second ask before more data as the stream ending, and waits for every
  // picture in flight to finish. False on an error.
  bool take() {
    if (!std::exchange(fresh_, false)) {
      return true;
    }
    Dav1dPicture picture{};
    auto result = dav1d_get_picture(context_, &picture);
    if (result == 0) {
      pending_.push_back(picture);
    }
    return (result == 0) || (result == DAV1D_ERR(EAGAIN));
  }

  // The pictures it has finished, until it has none, as the stream ends; false on an error.
  bool collect() {
    for (;;) {
      Dav1dPicture picture{};
      auto result = dav1d_get_picture(context_, &picture);
      if (result == DAV1D_ERR(EAGAIN)) {
        return true;
      }
      if (result != 0) {
        return false;
      }
      pending_.push_back(picture);
    }
  }

  void release() {
    if (held_) {
      dav1d_picture_unref(&shown_);
      held_ = false;
    }
  }

  Dav1dContext *context_ = nullptr;
  std::deque<Dav1dPicture> pending_;
  Dav1dPicture shown_{};
  bool held_ = false;
  // Whether a packet was sent since a picture was last asked for, and whether the stream ended.
  bool fresh_ = false;
  bool draining_ = false;
  Color color_;
};
} // namespace

std::unique_ptr<VideoDecoder> openVideo(const Track &track, unsigned threads) {
  if (!track.video) {
    return nullptr;
  }
  if (track.codec == Codec::kH264) {
    return openH264(track, threads);
  }
  if (track.codec == Codec::kHevc) {
    return openHevc(track, threads);
  }
  if (track.codec == Codec::kVp8 || track.codec == Codec::kVp9) {
    return openVpx(track, threads);
  }
  if (track.codec == Codec::kAv1) {
    auto decoder = std::make_unique<Av1>();
    return decoder->open(track, threads) ? std::move(decoder) : nullptr;
  }
  return nullptr;
}
} // namespace desktop::media
