#include "bytes.h"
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

  // An HEVC decoder configuration record's parameter sets, as start-coded units, and how long the
  // samples' length prefixes are: 22 bytes of profile and level, then arrays, each the type of its
  // units and how many there are.
  static bool parameters(const std::vector<uint8_t> &config, std::vector<uint8_t> &header,
                         int &lengthSize) {
    Bytes record(config);
    record.skip(21);
    lengthSize = (record.u8() & 0x3) + 1;
    auto arrays = record.u8();
    for (int array = 0; array < arrays; ++array) {
      record.skip(1);
      auto units = record.u16();
      for (int index = 0; index < units; ++index) {
        auto size = record.u16();
        auto unit = record.bytes(size);
        if (record.failed()) {
          return false;
        }
        header.insert(header.end(), {0, 0, 0, 1});
        header.insert(header.end(), unit.begin(), unit.end());
      }
    }
    return !record.failed() && !header.empty();
  }
};
} // namespace

std::unique_ptr<VideoDecoder> openHevc(const Track &track, unsigned threads) {
  auto decoder = std::make_unique<Ittiam<Hevc>>();
  return decoder->open(track, threads) ? std::move(decoder) : nullptr;
}
} // namespace desktop::media
