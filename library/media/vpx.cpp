#include "decoders.h"
#include <algorithm>
#include <cstdint>
#include <vpx/vp8dx.h>
#include <vpx/vpx_decoder.h>

// VP8 and VP9 through libvpx. See library/media/README.md#decoders.
namespace desktop::media {
namespace {

// What libvpx's color spaces name, as ISO/IEC 23091-2 numbers matrices.
uint8_t matrixOf(vpx_color_space_t space) {
  switch (space) {
  case VPX_CS_BT_601:
  case VPX_CS_SMPTE_170:
    return 6;
  case VPX_CS_BT_709:
    return 1;
  case VPX_CS_SMPTE_240:
    return 7;
  case VPX_CS_BT_2020:
    return 9;
  default:
    return 2;
  }
}

// libvpx decodes a packet at a time, and VP8 and VP9 show their pictures in the order they are
// decoded, so each picture carries its packet's time. A seek starts the decoder again, as libvpx
// has no reset.
class Vpx : public VideoDecoder {
public:
  bool open(const Track &track, unsigned threads) {
    interface_ = track.codec == Codec::kVp9 ? vpx_codec_vp9_dx() : vpx_codec_vp8_dx();
    threads_ = std::clamp(threads, 1u, 4u);
    matrix_ = track.matrix;
    fullRange_ = track.fullRange;
    return start();
  }

  ~Vpx() override { stop(); }

  bool send(const Packet &packet) override {
    if (!started_ || packet.data.empty()) {
      return false;
    }
    iterator_ = nullptr;
    // The time travels with the picture as libvpx's user data; times fit a pointer here.
    return vpx_codec_decode(
               &codec_, packet.data.data(), static_cast<unsigned int>(packet.data.size()),
               reinterpret_cast<void *>(static_cast<intptr_t>(packet.pts)), 0) == VPX_CODEC_OK;
  }

  bool receive(Picture &picture) override {
    if (!started_) {
      return false;
    }
    auto *image = vpx_codec_get_frame(&codec_, &iterator_);
    if (!image || image->d_w == 0 || image->d_h == 0) {
      return false;
    }
    picture.pts = static_cast<Time>(reinterpret_cast<intptr_t>(image->user_priv));
    picture.width = image->d_w;
    picture.height = image->d_h;
    picture.depth =
        (image->fmt & VPX_IMG_FMT_HIGHBITDEPTH) ? static_cast<uint8_t>(image->bit_depth) : 8;
    switch (image->fmt & ~VPX_IMG_FMT_HIGHBITDEPTH) {
    case VPX_IMG_FMT_I422:
      picture.chroma = Picture::Chroma::kHalf422;
      break;
    case VPX_IMG_FMT_I444:
      picture.chroma = Picture::Chroma::kFull444;
      break;
    case VPX_IMG_FMT_I420:
    case VPX_IMG_FMT_YV12:
      picture.chroma = Picture::Chroma::kHalf420;
      break;
    default:
      return false;
    }
    auto yv12 = (image->fmt & ~VPX_IMG_FMT_HIGHBITDEPTH) == VPX_IMG_FMT_YV12;
    picture.planes[0] = image->planes[VPX_PLANE_Y];
    picture.planes[1] = image->planes[yv12 ? VPX_PLANE_V : VPX_PLANE_U];
    picture.planes[2] = image->planes[yv12 ? VPX_PLANE_U : VPX_PLANE_V];
    picture.strides[0] = static_cast<size_t>(image->stride[VPX_PLANE_Y]);
    picture.strides[1] = static_cast<size_t>(image->stride[yv12 ? VPX_PLANE_V : VPX_PLANE_U]);
    picture.strides[2] = static_cast<size_t>(image->stride[yv12 ? VPX_PLANE_U : VPX_PLANE_V]);
    picture.matrix = matrix_ != 2 ? matrix_ : matrixOf(image->cs);
    picture.fullRange = matrix_ != 2 ? fullRange_ : image->range == VPX_CR_FULL_RANGE;
    return true;
  }

  void drain() override {
    if (started_) {
      iterator_ = nullptr;
      vpx_codec_decode(&codec_, nullptr, 0, nullptr, 0);
    }
  }

  void reset() override {
    stop();
    start();
  }

private:
  bool start() {
    vpx_codec_dec_cfg_t configuration{threads_, 0, 0};
    started_ = vpx_codec_dec_init(&codec_, interface_, &configuration, 0) == VPX_CODEC_OK;
    iterator_ = nullptr;
    return started_;
  }

  void stop() {
    if (started_) {
      vpx_codec_destroy(&codec_);
      started_ = false;
    }
  }

  vpx_codec_iface_t *interface_ = nullptr;
  vpx_codec_ctx_t codec_{};
  vpx_codec_iter_t iterator_ = nullptr;
  bool started_ = false;
  unsigned threads_ = 1;
  uint8_t matrix_ = 2;
  bool fullRange_ = false;
};
} // namespace

std::unique_ptr<VideoDecoder> openVpx(const Track &track, unsigned threads) {
  auto decoder = std::make_unique<Vpx>();
  return decoder->open(track, threads) ? std::move(decoder) : nullptr;
}
} // namespace desktop::media
