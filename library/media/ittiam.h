/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Decoding with Android's libavc and libhevc
 *   Desktop Libraries
 **********************************************************/
#pragma once
#include <algorithm>
#include <array>
#include <cstdlib>
#include <deque>
#include <media/media.h>
#include <vector>

// What Android's H.264 and HEVC decoders share: one entry point taking a command in its input,
// the same commands and structures, and the stream as start codes before each unit. Included by
// avc.cpp and hevc.cpp after their own library's headers, each of which defines these structures
// for its library alone, so each is compiled against one. See library/media/README.md#decoders.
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

// A decoder over one of the libraries, `Api` naming its structures and commands. Pictures come out
// in presentation order, into buffers of this decoder's, each with the slot of the time its packet
// was presented at.
template <typename Api> class Ittiam : public VideoDecoder {
public:
  bool open(const Track &track, unsigned threads) {
    if (!track.config.empty() && !Api::parameters(track.config, header_, lengthSize_)) {
      return false;
    }
    matrix_ = track.matrix;
    fullRange_ = track.fullRange;
    threads_ = std::clamp(threads, 1u, 4u);
    return create();
  }

  ~Ittiam() override { destroy(); }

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
    Api::call(codec_, &input, &output);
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
    Api::call(codec_, &input, &output);
    configure();
  }

private:
  // Buffers the decoder writes pictures into, each given to one call, so a picture received stays
  // until four more calls have been made.
  static constexpr size_t kBufferSets = 4;
  static constexpr size_t kSlots = 64;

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
    typename Api::Create input{};
    typename Api::Created output{};
    input.s_ivd_create_ip_t.e_cmd = IVD_CMD_CREATE;
    input.s_ivd_create_ip_t.u4_share_disp_buf = 0;
    input.s_ivd_create_ip_t.e_output_format = IV_YUV_420P;
    input.s_ivd_create_ip_t.pf_aligned_alloc = alignedAlloc;
    input.s_ivd_create_ip_t.pf_aligned_free = alignedFree;
    input.s_ivd_create_ip_t.pv_mem_ctxt = nullptr;
    input.s_ivd_create_ip_t.u4_size = sizeof(input);
    input.u4_keep_threads_active = 1;
    Api::creating(input);
    output.s_ivd_create_op_t.u4_size = sizeof(output);
    if (Api::call(nullptr, &input, &output) != IV_SUCCESS || !output.s_ivd_create_op_t.pv_handle) {
      return false;
    }
    codec_ = static_cast<iv_obj_t *>(output.s_ivd_create_op_t.pv_handle);
    codec_->pv_fxns = Api::function();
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
    Api::call(codec_, &input, &output);
    codec_ = nullptr;
  }

  // How many threads it decodes with, and the parameter sets, decoded as headers before pictures.
  void configure() {
    typename Api::Cores cores{};
    typename Api::CoresSet coresSet{};
    cores.e_cmd = IVD_CMD_VIDEO_CTL;
    cores.e_sub_cmd = static_cast<IVD_CONTROL_API_COMMAND_TYPE_T>(Api::kCores);
    cores.u4_num_cores = threads_;
    cores.u4_size = sizeof(cores);
    coresSet.u4_size = sizeof(coresSet);
    Api::call(codec_, &cores, &coresSet);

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
    Api::call(codec_, &input, &output);
  }

  // Where the stream says its colors are, when the container did not.
  void colors() {
    if (matrix_ != 2) {
      return;
    }
    typename Api::Vui input{};
    typename Api::VuiGot output{};
    input.e_cmd = IVD_CMD_VIDEO_CTL;
    input.e_sub_cmd = static_cast<IVD_CONTROL_API_COMMAND_TYPE_T>(Api::kVui);
    input.u4_size = sizeof(input);
    output.u4_size = sizeof(output);
    if (Api::call(codec_, &input, &output) == IV_SUCCESS) {
      matrix_ = Api::matrix(output);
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
    if (Api::call(codec_, &input, &output) != IV_SUCCESS || output.u4_min_num_out_bufs > 3) {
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
    typename Api::DecodeIn input{};
    typename Api::DecodeOut output{};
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
    auto status = Api::call(codec_, &input, &output);
    result = output.s_ivd_video_decode_op_t;
    return status;
  }

  // The picture a call gave, if it gave one: samples of a byte, or of two bytes at more than 8
  // bits, the strides counted in samples.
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
    picture.depth = Api::depth(output);
    picture.chroma = Picture::Chroma::kHalf420;
    size_t sample = picture.depth > 8 ? 2 : 1;
    picture.planes[0] = static_cast<const uint8_t *>(frame.pv_y_buf);
    picture.planes[1] = static_cast<const uint8_t *>(frame.pv_u_buf);
    picture.planes[2] = static_cast<const uint8_t *>(frame.pv_v_buf);
    picture.strides[0] = frame.u4_y_strd * sample;
    picture.strides[1] = frame.u4_u_strd * sample;
    picture.strides[2] = frame.u4_v_strd * sample;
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
} // namespace
} // namespace desktop::media
