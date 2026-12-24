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
  // The parts of these a stream leaves out are 2, unsaid, as the standard has them.
  static Color color(const VuiGot &vui) {
    return {vui.u1_colour_primaries, vui.u1_transfer_characteristics, vui.u1_matrix_coefficients,
            vui.u1_video_full_range_flag != 0};
  }
  // What the display the picture last given was mastered on reaches, in units of 0.0001 cd/m², or
  // 0. The decoder does not read a content light level.
  static uint16_t peak(iv_obj_t *codec) {
    ihevcd_cxa_ctl_get_sei_mastering_params_ip_t input{};
    ihevcd_cxa_ctl_get_sei_mastering_params_op_t output{};
    input.e_cmd = IVD_CMD_VIDEO_CTL;
    input.e_sub_cmd =
        static_cast<IVD_CONTROL_API_COMMAND_TYPE_T>(IHEVCD_CXA_CMD_CTL_GET_SEI_MASTERING_PARAMS);
    input.u4_size = sizeof(input);
    output.u4_size = sizeof(output);
    return call(codec, &input, &output) == IV_SUCCESS
               ? Color::peakOf(0, output.u4_max_display_mastering_luminance / 10000.0)
               : 0;
  }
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
