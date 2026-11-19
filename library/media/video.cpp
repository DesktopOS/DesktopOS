#include "bytes.h"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <dav1d/dav1d.h>
#include <deque>
#include <media/media.h>

extern "C" {
#include "ih264_typedefs.h"
#include "ih264d.h"
#include "iv.h"
#include "ivd.h"
}

// Decoding pictures on the processor: H.264 with Android's libavc, and AV1 with dav1d. See
// library/media/README.md#decoders.
namespace desktop::media {
namespace {

void *alignedAlloc(void *, WORD32 alignment, WORD32 size) {
  void *buffer = nullptr;
  if (size <= 0 ||
      ::posix_memalign(&buffer, static_cast<size_t>(alignment), static_cast<size_t>(size)) != 0) {
    return nullptr;
  }
  return buffer;
}

void alignedFree(void *, void *buffer) { std::free(buffer); }

// libavc's single entry point, which every call goes through with a command in its input.
IV_API_CALL_STATUS_T call(iv_obj_t *codec, void *input, void *output) {
  return ih264d_api_function(codec, input, output);
}

// H.264 through libavc. It takes the stream as start codes before each unit, so a sample's units,
// which MP4 prefixes with their lengths, are rewritten so, and the parameter sets the decoder
// configuration record holds are given first and after each reset. Pictures come out in
// presentation order, into buffers of this decoder's, each with the slot of the time its packet
// was presented at.
class H264 : public VideoDecoder {
public:
  bool open(const Track &track, unsigned threads) {
    if (!track.config.empty() && !parameters(track.config)) {
      return false;
    }
    matrix_ = track.matrix;
    fullRange_ = track.fullRange;
    threads_ = std::clamp(threads, 1u, 4u);
    return create();
  }

  ~H264() override { destroy(); }

  bool send(const Packet &packet) override {
    if (!codec_) {
      return false;
    }
    auto stream = lengthSize_ ? startCodes(packet.data) : packet.data;
    if (stream.empty()) {
      return false;
    }
    // A stream carrying its parameter sets itself says its size in its first picture's.
    if (!sized_) {
      mode(IVD_DECODE_HEADER);
      ivd_video_decode_op_t output{};
      decode(stream.data(), stream.size(), 0, output);
      size(output.u4_pic_wd, output.u4_pic_ht);
      colors();
      mode(IVD_DECODE_FRAME);
      if (!sized_) {
        return false;
      }
    }
    auto slot = next_++ % kSlots;
    stamps_[slot] = packet.pts;
    size_t at = 0;
    auto decoded = false;
    // A unit is decoded a picture a call; what is left of the stream goes in the next.
    for (int calls = 0; at < stream.size() && calls < 16; ++calls) {
      ivd_video_decode_op_t output{};
      auto status = decode(stream.data() + at, stream.size() - at, slot, output);
      if ((output.u4_error_code & 0xff) == IVD_RES_CHANGED) {
        // A new size: the decoder starts again, with buffers for it.
        reset();
        if (!sized_) {
          return false;
        }
        continue;
      }
      decoded |= status == IV_SUCCESS;
      take(output);
      if (output.u4_num_bytes_consumed == 0) {
        break;
      }
      at += output.u4_num_bytes_consumed;
    }
    return decoded;
  }

  bool receive(Picture &picture) override {
    if (pending_.empty() && draining_ && codec_ && sized_) {
      // Each flushed call gives one of the pictures held back for reordering.
      ivd_video_decode_op_t output{};
      decode(nullptr, 0, 0, output);
      if (!output.u4_output_present) {
        draining_ = false;
      }
      take(output);
    }
    if (pending_.empty()) {
      return false;
    }
    picture = pending_.front();
    pending_.pop_front();
    return true;
  }

  void drain() override {
    if (!codec_) {
      return;
    }
    ivd_ctl_flush_ip_t input{};
    ivd_ctl_flush_op_t output{};
    input.e_cmd = IVD_CMD_VIDEO_CTL;
    input.e_sub_cmd = IVD_CMD_CTL_FLUSH;
    input.u4_size = sizeof(input);
    output.u4_size = sizeof(output);
    call(codec_, &input, &output);
    draining_ = true;
  }

  void reset() override {
    pending_.clear();
    draining_ = false;
    if (!codec_) {
      return;
    }
    ivd_ctl_reset_ip_t input{};
    ivd_ctl_reset_op_t output{};
    input.e_cmd = IVD_CMD_VIDEO_CTL;
    input.e_sub_cmd = IVD_CMD_CTL_RESET;
    input.u4_size = sizeof(input);
    output.u4_size = sizeof(output);
    call(codec_, &input, &output);
    configure();
  }

private:
  // Buffers the decoder writes pictures into, each given to one call, so a picture received stays
  // until four more calls have been made.
  static constexpr size_t kBufferSets = 4;
  static constexpr size_t kSlots = 64;

  // The record's sequence and picture parameter sets, as start-coded units, and how long the
  // samples' length prefixes are.
  bool parameters(const std::vector<uint8_t> &config) {
    Bytes record(config);
    if (record.u8() != 1) {
      return false;
    }
    record.skip(3);
    lengthSize_ = (record.u8() & 0x3) + 1;
    for (int kind = 0; kind < 2; ++kind) {
      auto count = kind == 0 ? record.u8() & 0x1f : record.u8();
      for (int index = 0; index < count; ++index) {
        auto size = record.u16();
        auto unit = record.bytes(size);
        if (record.failed()) {
          return false;
        }
        header_.insert(header_.end(), {0, 0, 0, 1});
        header_.insert(header_.end(), unit.begin(), unit.end());
      }
    }
    return !header_.empty();
  }

  std::vector<uint8_t> startCodes(const std::vector<uint8_t> &sample) const {
    std::vector<uint8_t> stream;
    stream.reserve(sample.size() + 16);
    size_t at = 0;
    while (sample.size() - at > static_cast<size_t>(lengthSize_)) {
      size_t size = 0;
      for (int index = 0; index < lengthSize_; ++index) {
        size = (size << 8) | sample[at++];
      }
      if (size == 0 || size > sample.size() - at) {
        break;
      }
      stream.insert(stream.end(), {0, 0, 0, 1});
      stream.insert(stream.end(), sample.begin() + static_cast<ptrdiff_t>(at),
                    sample.begin() + static_cast<ptrdiff_t>(at + size));
      at += size;
    }
    return stream;
  }

  bool create() {
    ih264d_create_ip_t input{};
    ih264d_create_op_t output{};
    input.s_ivd_create_ip_t.e_cmd = IVD_CMD_CREATE;
    input.s_ivd_create_ip_t.u4_share_disp_buf = 0;
    input.s_ivd_create_ip_t.e_output_format = IV_YUV_420P;
    input.s_ivd_create_ip_t.pf_aligned_alloc = alignedAlloc;
    input.s_ivd_create_ip_t.pf_aligned_free = alignedFree;
    input.s_ivd_create_ip_t.pv_mem_ctxt = nullptr;
    input.s_ivd_create_ip_t.u4_size = sizeof(input);
    input.u4_keep_threads_active = 1;
    output.s_ivd_create_op_t.u4_size = sizeof(output);
    if (call(nullptr, &input, &output) != IV_SUCCESS || !output.s_ivd_create_op_t.pv_handle) {
      return false;
    }
    codec_ = static_cast<iv_obj_t *>(output.s_ivd_create_op_t.pv_handle);
    codec_->pv_fxns = reinterpret_cast<void *>(&ih264d_api_function);
    codec_->u4_size = sizeof(iv_obj_t);
    configure();
    return true;
  }

  void destroy() {
    if (!codec_) {
      return;
    }
    ivd_delete_ip_t input{};
    ivd_delete_op_t output{};
    input.e_cmd = IVD_CMD_DELETE;
    input.u4_size = sizeof(input);
    output.u4_size = sizeof(output);
    call(codec_, &input, &output);
    codec_ = nullptr;
  }

  // How many threads it decodes with, and the parameter sets, decoded as headers before pictures.
  void configure() {
    ih264d_ctl_set_num_cores_ip_t cores{};
    ih264d_ctl_set_num_cores_op_t coresDone{};
    cores.e_cmd = IVD_CMD_VIDEO_CTL;
    cores.e_sub_cmd = static_cast<IVD_CONTROL_API_COMMAND_TYPE_T>(IH264D_CMD_CTL_SET_NUM_CORES);
    cores.u4_num_cores = threads_;
    cores.u4_size = sizeof(cores);
    coresDone.u4_size = sizeof(coresDone);
    call(codec_, &cores, &coresDone);

    mode(IVD_DECODE_HEADER);
    if (!header_.empty()) {
      ivd_video_decode_op_t output{};
      decode(header_.data(), header_.size(), 0, output);
      size(output.u4_pic_wd, output.u4_pic_ht);
      colors();
    }
    mode(IVD_DECODE_FRAME);
  }

  void mode(IVD_VIDEO_DECODE_MODE_T mode) {
    ivd_ctl_set_config_ip_t input{};
    ivd_ctl_set_config_op_t output{};
    input.u4_disp_wd = 0;
    input.e_frm_skip_mode = IVD_SKIP_NONE;
    input.e_frm_out_mode = IVD_DISPLAY_FRAME_OUT;
    input.e_vid_dec_mode = mode;
    input.e_cmd = IVD_CMD_VIDEO_CTL;
    input.e_sub_cmd = IVD_CMD_CTL_SETPARAMS;
    input.u4_size = sizeof(input);
    output.u4_size = sizeof(output);
    call(codec_, &input, &output);
  }

  // Where the stream says its colors are, when the container did not.
  void colors() {
    if (matrix_ != 2) {
      return;
    }
    ih264d_ctl_get_vui_params_ip_t input{};
    ih264d_ctl_get_vui_params_op_t output{};
    input.e_cmd = IVD_CMD_VIDEO_CTL;
    input.e_sub_cmd = static_cast<IVD_CONTROL_API_COMMAND_TYPE_T>(IH264D_CMD_CTL_GET_VUI_PARAMS);
    input.u4_size = sizeof(input);
    output.u4_size = sizeof(output);
    if (call(codec_, &input, &output) == IV_SUCCESS) {
      matrix_ = output.u1_matrix_coeffs;
      fullRange_ = output.u1_video_full_range_flag != 0;
    }
  }

  // Buffers for pictures of the size the decoder asks for.
  void size(uint32_t width, uint32_t height) {
    if (width == 0 || height == 0 || width > 8192 || height > 8192) {
      return;
    }
    ivd_ctl_getbufinfo_ip_t input{};
    ivd_ctl_getbufinfo_op_t output{};
    input.e_cmd = IVD_CMD_VIDEO_CTL;
    input.e_sub_cmd = IVD_CMD_CTL_GETBUFINFO;
    input.u4_size = sizeof(input);
    output.u4_size = sizeof(output);
    if (call(codec_, &input, &output) != IV_SUCCESS || output.u4_min_num_out_bufs > 3) {
      return;
    }
    planes_ = output.u4_min_num_out_bufs;
    for (auto &set : buffers_) {
      for (uint32_t plane = 0; plane < planes_; ++plane) {
        set[plane].assign(output.u4_min_out_buf_size[plane], 0);
      }
    }
    sized_ = true;
  }

  IV_API_CALL_STATUS_T decode(const uint8_t *bytes, size_t count, uint32_t slot,
                              ivd_video_decode_op_t &result) {
    ih264d_video_decode_ip_t input{};
    ih264d_video_decode_op_t output{};
    auto &decoding = input.s_ivd_video_decode_ip_t;
    decoding.e_cmd = IVD_CMD_VIDEO_DECODE;
    decoding.u4_ts = slot;
    decoding.pv_stream_buffer = const_cast<uint8_t *>(bytes);
    decoding.u4_num_Bytes = static_cast<UWORD32>(count);
    decoding.u4_size = sizeof(input);
    if (sized_) {
      auto &set = buffers_[set_++ % kBufferSets];
      decoding.s_out_buffer.u4_num_bufs = planes_;
      for (uint32_t plane = 0; plane < planes_; ++plane) {
        decoding.s_out_buffer.pu1_bufs[plane] = set[plane].data();
        decoding.s_out_buffer.u4_min_out_buf_size[plane] = static_cast<UWORD32>(set[plane].size());
      }
    }
    output.s_ivd_video_decode_op_t.u4_size = sizeof(output);
    auto status = call(codec_, &input, &output);
    result = output.s_ivd_video_decode_op_t;
    return status;
  }

  // The picture a call gave, if it gave one.
  void take(const ivd_video_decode_op_t &output) {
    if (!output.u4_output_present) {
      return;
    }
    const auto &frame = output.s_disp_frm_buf;
    if (!frame.pv_y_buf || !frame.pv_u_buf || !frame.pv_v_buf || frame.u4_y_wd == 0 ||
        frame.u4_y_ht == 0) {
      return;
    }
    Picture picture;
    picture.pts = stamps_[output.u4_ts % kSlots];
    picture.width = frame.u4_y_wd;
    picture.height = frame.u4_y_ht;
    picture.chroma = Picture::Chroma::kHalf420;
    picture.planes[0] = static_cast<const uint8_t *>(frame.pv_y_buf);
    picture.planes[1] = static_cast<const uint8_t *>(frame.pv_u_buf);
    picture.planes[2] = static_cast<const uint8_t *>(frame.pv_v_buf);
    picture.strides[0] = frame.u4_y_strd;
    picture.strides[1] = frame.u4_u_strd;
    picture.strides[2] = frame.u4_v_strd;
    picture.matrix = matrix_;
    picture.fullRange = fullRange_;
    pending_.push_back(picture);
    // A picture whose buffers the next calls write over is not kept that long.
    while (pending_.size() >= kBufferSets) {
      pending_.pop_front();
    }
  }

  iv_obj_t *codec_ = nullptr;
  std::vector<uint8_t> header_;
  int lengthSize_ = 0;
  unsigned threads_ = 1;
  uint8_t matrix_ = 2;
  bool fullRange_ = false;
  bool sized_ = false, draining_ = false;
  uint32_t planes_ = 0;
  std::array<std::array<std::vector<uint8_t>, 3>, kBufferSets> buffers_;
  size_t set_ = 0;
  std::array<Time, kSlots> stamps_{};
  uint32_t next_ = 0;
  std::deque<Picture> pending_;
};

// AV1 through dav1d, whose pictures are reference counted: the one last given stays referenced
// until the next is asked for.
class Av1 : public VideoDecoder {
public:
  bool open(const Track &track, unsigned threads) {
    Dav1dSettings settings;
    dav1d_default_settings(&settings);
    settings.n_threads = static_cast<int>(std::clamp(threads, 1u, 4u));
    settings.max_frame_delay = 1;
    settings.logger.callback = nullptr;
    matrix_ = track.matrix;
    fullRange_ = track.fullRange;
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
      if (result == 0) {
        continue;
      }
      if (result != DAV1D_ERR(EAGAIN)) {
        dav1d_data_unref(&data);
        return false;
      }
      // Its pictures are taken first, to make room.
      if (!collect()) {
        dav1d_data_unref(&data);
        return false;
      }
    }
    return true;
  }

  bool receive(Picture &picture) override {
    release();
    if (pending_.empty()) {
      collect();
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
    picture.matrix = matrix_;
    picture.fullRange = fullRange_;
    if (shown_.seq_hdr && matrix_ == 2) {
      picture.matrix = static_cast<uint8_t>(shown_.seq_hdr->mtrx);
      picture.fullRange = shown_.seq_hdr->color_range != 0;
    }
    return true;
  }

  void drain() override { collect(); }

  void reset() override {
    release();
    for (auto &picture : pending_) {
      dav1d_picture_unref(&picture);
    }
    pending_.clear();
    dav1d_flush(context_);
  }

private:
  // The pictures it has finished, until it has none; false on an error.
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
  uint8_t matrix_ = 2;
  bool fullRange_ = false;
};
} // namespace

std::unique_ptr<VideoDecoder> openVideo(const Track &track, unsigned threads) {
  if (!track.video) {
    return nullptr;
  }
  if (track.codec == Codec::kH264) {
    auto decoder = std::make_unique<H264>();
    return decoder->open(track, threads) ? std::move(decoder) : nullptr;
  }
  if (track.codec == Codec::kAv1) {
    auto decoder = std::make_unique<Av1>();
    return decoder->open(track, threads) ? std::move(decoder) : nullptr;
  }
  return nullptr;
}
} // namespace desktop::media
