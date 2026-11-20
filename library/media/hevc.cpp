#include "decoders.h"

extern "C" {
#include "ihevc_typedefs.h"
#include "ihevcd_cxa.h"
#include "iv.h"
#include "ivd.h"
}

#include "ittiam.h"

// HEVC through Android's libhevc, Main and Main 10 in 4:2:0. See library/media/README.md#decoders.
namespace desktop::media {
namespace {

struct Hevc {
  using Create = ihevcd_cxa_create_ip_t;
  using Created = ihevcd_cxa_create_op_t;
  using DecodeIn = ihevcd_cxa_video_decode_ip_t;
  using DecodeOut = ihevcd_cxa_video_decode_op_t;
  using Cores = ihevcd_cxa_ctl_set_num_cores_ip_t;
  using CoresSet = ihevcd_cxa_ctl_set_num_cores_op_t;
  using Vui = ihevcd_cxa_ctl_get_vui_params_ip_t;
  using VuiGot = ihevcd_cxa_ctl_get_vui_params_op_t;
  static constexpr int kCores = IHEVCD_CXA_CMD_CTL_SET_NUM_CORES;
  static constexpr int kVui = IHEVCD_CXA_CMD_CTL_GET_VUI_PARAMS;

  static IV_API_CALL_STATUS_T call(iv_obj_t *codec, void *input, void *output) {
    return ihevcd_cxa_api_function(codec, input, output);
  }
  static void *function() { return reinterpret_cast<void *>(&ihevcd_cxa_api_function); }
  // Ten bits a sample as well as eight, in 4:2:0, the chroma format of the decoder's output.
  static void creating(Create &create) {
    create.u4_enable_hbd = 1;
    create.u4_enable_yuv_formats = 1u << 1;
  }
  static uint8_t matrix(const VuiGot &vui) { return vui.u1_matrix_coefficients; }
  static uint8_t depth(const ivd_video_decode_op_t &output) {
    return output.u4_bit_depth > 8 ? static_cast<uint8_t>(output.u4_bit_depth) : 8;
  }
  // The configuration record's parameter sets (units.h).
  static bool parameters(const std::vector<uint8_t> &config, std::vector<uint8_t> &header,
                         int &lengthSize) {
    return hevcParameters(config, header, lengthSize);
  }
};
} // namespace

std::unique_ptr<VideoDecoder> openHevc(const Track &track, unsigned threads) {
  auto decoder = std::make_unique<Ittiam<Hevc>>();
  return decoder->open(track, threads) ? std::move(decoder) : nullptr;
}
} // namespace desktop::media
