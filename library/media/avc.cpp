#include "bytes.h"
#include "decoders.h"

extern "C" {
#include "ih264_typedefs.h"
#include "ih264d.h"
#include "iv.h"
#include "ivd.h"
}

#include "ittiam.h"

// H.264 through Android's libavc. See library/media/README.md#decoders.
namespace desktop::media {
namespace {

struct Avc {
  using Create = ih264d_create_ip_t;
  using Created = ih264d_create_op_t;
  using DecodeIn = ih264d_video_decode_ip_t;
  using DecodeOut = ih264d_video_decode_op_t;
  using Cores = ih264d_ctl_set_num_cores_ip_t;
  using CoresSet = ih264d_ctl_set_num_cores_op_t;
  using Vui = ih264d_ctl_get_vui_params_ip_t;
  using VuiGot = ih264d_ctl_get_vui_params_op_t;
  static constexpr int kCores = IH264D_CMD_CTL_SET_NUM_CORES;
  static constexpr int kVui = IH264D_CMD_CTL_GET_VUI_PARAMS;

  static IV_API_CALL_STATUS_T call(iv_obj_t *codec, void *input, void *output) {
    return ih264d_api_function(codec, input, output);
  }
  static void *function() { return reinterpret_cast<void *>(&ih264d_api_function); }
  static void creating(Create &) {}
  static uint8_t matrix(const VuiGot &vui) { return vui.u1_matrix_coeffs; }
  static uint8_t depth(const ivd_video_decode_op_t &) { return 8; }

  // An AVC decoder configuration record's sequence and picture parameter sets, as start-coded
  // units, and how long the samples' length prefixes are.
  static bool parameters(const std::vector<uint8_t> &config, std::vector<uint8_t> &header,
                         int &lengthSize) {
    Bytes record(config);
    if (record.u8() != 1) {
      return false;
    }
    record.skip(3);
    lengthSize = (record.u8() & 0x3) + 1;
    for (int kind = 0; kind < 2; ++kind) {
      auto count = kind == 0 ? record.u8() & 0x1f : record.u8();
      for (int index = 0; index < count; ++index) {
        auto size = record.u16();
        auto unit = record.bytes(size);
        if (record.failed()) {
          return false;
        }
        header.insert(header.end(), {0, 0, 0, 1});
        header.insert(header.end(), unit.begin(), unit.end());
      }
    }
    return !header.empty();
  }
};
} // namespace

std::unique_ptr<VideoDecoder> openH264(const Track &track, unsigned threads) {
  auto decoder = std::make_unique<Ittiam<Avc>>();
  return decoder->open(track, threads) ? std::move(decoder) : nullptr;
}
} // namespace desktop::media
