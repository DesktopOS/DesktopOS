/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The display engine's bandwidth and deadlines
 *   Desktop Drivers
 **********************************************************/
#include "bandwidth.h"

#include "dcn.h"

#include <algorithm>
#include <cstring>
#include <memory>

extern "C" {
#include "dcn_calc_auto.h"
#include "dcn_calc_math.h"
#include "dml1_display_rq_dlg_calc.h"
}

namespace desktop::amdgpu {
namespace {

// The bounding box amdgpu's display core starts from for DCN 1.0 (dcn10_soc_defaults and
// dcn10_ip_defaults in dcn_calcs.c, "from spreadsheet rev#247"), before the SMU's clock levels
// replace its fabric bandwidths and display controller clocks. Raven 2's changes are left out.
constexpr float kSrExitUs = 17;
constexpr float kSrEnterPlusExitUs = 19;
constexpr float kUrgentLatencyUs = 4;
constexpr float kDramClockChangeLatencyUs = 17;
constexpr float kWriteBackLatencyUs = 12;
constexpr float kPercentOfIdealDramBandwidth = 80;
constexpr float kDisplayControllerMhz[4] = {300, 600, 626, 655};
constexpr float kMaxDisplayClockMhz[4] = {626, 960, 1029, 1108};
constexpr float kMaxDppClockMhz[4] = {400, 626, 686, 720};
constexpr float kPhyClockMhz[4] = {600, 800, 847, 900};
constexpr float kFabricBandwidthGbps[4] = {12.8f, 29.866f, 34.133f, 38.4f};
constexpr float kSocClockMhz = 208;
constexpr float kDownspreadingPercent = 0.5f;
constexpr float kRoundTripPingLatencyCycles = 128;
constexpr float kUrgentOutOfOrderReturnPerChannel = 256;
constexpr float kVmmPageSize = 4096;
constexpr float kReturnBusWidth = 64;
constexpr float kPercentDisplayBandwidthLimit = 0.3f;

// dcn1_0_ip and dcn1_0_soc (dcn10_fpu.c) as dcn_bw_sync_calcs_and_dml leaves them, for the part
// of the display mode library the deadlines read.
constexpr unsigned kDetBufferKbytes = 164;
constexpr unsigned kDpteBufferPteRequests = 42;
constexpr unsigned kMinVblankLines = 14;
constexpr unsigned kDppclkDelaySubtotal = 90;
constexpr unsigned kDispclkDelaySubtotal = 42;

// The DCHUB reference clock the deadlines and watermarks count in.
constexpr double kReferenceMhz = 48;

// amdgpu's debug defaults for DCN 1.0 (debug_defaults_drv): the display clock never under 100 MHz,
// which the SMU needs, and the data fabric raised to the voltage level's.
constexpr uint32_t kMinDisplayClockKhz = 100'000;

// What a watermark register holds at most (hubbub1_program_watermarks' convert_and_clamp).
constexpr uint32_t kWatermarkLimit = 0x1fffff;

// The hub's registers each pipe's schedule writes, the first pipe's, in hubp1_setup's order
// (hubp1_program_requestor, hubp1_program_deadline, hubp1_vready_workaround), then
// hubp1_setup_interdependent's.
constexpr Register kExpansionMode{Block::kDce, 2, 0x059b, "HUBPREQ0_DCN_EXPANSION_MODE"};
constexpr Register kReqSizeConfig{Block::kDce, 2, 0x0564, "HUBP0_DCHUBP_REQ_SIZE_CONFIG"};
constexpr Register kReqSizeConfigC{Block::kDce, 2, 0x0565, "HUBP0_DCHUBP_REQ_SIZE_CONFIG_C"};
constexpr Register kBlankOffset0{Block::kDce, 2, 0x05b6, "HUBPREQ0_BLANK_OFFSET_0"};
constexpr Register kBlankOffset1{Block::kDce, 2, 0x05b7, "HUBPREQ0_BLANK_OFFSET_1"};
constexpr Register kDstDimensions{Block::kDce, 2, 0x05b8, "HUBPREQ0_DST_DIMENSIONS"};
constexpr Register kDstAfterScaler{Block::kDce, 2, 0x05b9, "HUBPREQ0_DST_AFTER_SCALER"};
constexpr Register kRefFreqToPixFreq{Block::kDce, 2, 0x05cc, "HUBPREQ0_REF_FREQ_TO_PIX_FREQ"};
constexpr Register kVblankParameters1{Block::kDce, 2, 0x05bd, "HUBPREQ0_VBLANK_PARAMETERS_1"};
constexpr Register kNomParameters0{Block::kDce, 2, 0x05c1, "HUBPREQ0_NOM_PARAMETERS_0"};
constexpr Register kNomParameters1{Block::kDce, 2, 0x05c2, "HUBPREQ0_NOM_PARAMETERS_1"};
constexpr Register kNomParameters4{Block::kDce, 2, 0x05c5, "HUBPREQ0_NOM_PARAMETERS_4"};
constexpr Register kNomParameters5{Block::kDce, 2, 0x05c6, "HUBPREQ0_NOM_PARAMETERS_5"};
constexpr Register kPerLineDelivery{Block::kDce, 2, 0x05ca, "HUBPREQ0_PER_LINE_DELIVERY"};
constexpr Register kVblankParameters2{Block::kDce, 2, 0x05be, "HUBPREQ0_VBLANK_PARAMETERS_2"};
constexpr Register kNomParameters2{Block::kDce, 2, 0x05c3, "HUBPREQ0_NOM_PARAMETERS_2"};
constexpr Register kNomParameters3{Block::kDce, 2, 0x05c4, "HUBPREQ0_NOM_PARAMETERS_3"};
constexpr Register kNomParameters6{Block::kDce, 2, 0x05c7, "HUBPREQ0_NOM_PARAMETERS_6"};
constexpr Register kNomParameters7{Block::kDce, 2, 0x05c8, "HUBPREQ0_NOM_PARAMETERS_7"};
constexpr Register kTtuQosWm{Block::kDce, 2, 0x059c, "HUBPREQ0_DCN_TTU_QOS_WM"};
constexpr Register kSurf0TtuCntl0{Block::kDce, 2, 0x059e, "HUBPREQ0_DCN_SURF0_TTU_CNTL0"};
constexpr Register kSurf1TtuCntl0{Block::kDce, 2, 0x05a0, "HUBPREQ0_DCN_SURF1_TTU_CNTL0"};
constexpr Register kCur0TtuCntl0{Block::kDce, 2, 0x05a2, "HUBPREQ0_DCN_CUR0_TTU_CNTL0"};
constexpr Register kHubpreqDebugDb{Block::kDce, 2, 0x0569, "HUBP0_HUBPREQ_DEBUG_DB"};
constexpr Register kPrefetchSettings{Block::kDce, 2, 0x05ba, "HUBPREQ0_PREFETCH_SETTINS"};
constexpr Register kPrefetchSettingsC{Block::kDce, 2, 0x05bb, "HUBPREQ0_PREFETCH_SETTINS_C"};
constexpr Register kVblankParameters0{Block::kDce, 2, 0x05bc, "HUBPREQ0_VBLANK_PARAMETERS_0"};
constexpr Register kVblankParameters3{Block::kDce, 2, 0x05bf, "HUBPREQ0_VBLANK_PARAMETERS_3"};
constexpr Register kVblankParameters4{Block::kDce, 2, 0x05c0, "HUBPREQ0_VBLANK_PARAMETERS_4"};
constexpr Register kPerLineDeliveryPre{Block::kDce, 2, 0x05c9, "HUBPREQ0_PER_LINE_DELIVERY_PRE"};
constexpr Register kSurf0TtuCntl1{Block::kDce, 2, 0x059f, "HUBPREQ0_DCN_SURF0_TTU_CNTL1"};
constexpr Register kSurf1TtuCntl1{Block::kDce, 2, 0x05a1, "HUBPREQ0_DCN_SURF1_TTU_CNTL1"};
constexpr Register kCur0TtuCntl1{Block::kDce, 2, 0x05a3, "HUBPREQ0_DCN_CUR0_TTU_CNTL1"};
constexpr Register kGlobalTtuCntl{Block::kDce, 2, 0x059d, "HUBPREQ0_DCN_GLOBAL_TTU_CNTL"};

// HUBPREQ_DEBUG_DB's bits hubp1_vready_workaround sets: the hack mode off, and the fix for a
// global sync whose vertical ready falls before the blank ends.
constexpr uint32_t kDebugHackModeDisable = 0x0100;
constexpr uint32_t kDebugVreadyFix = 0x1000;

// A field `value` at `shift`, cut to `mask` as amdgpu's REG_SET does.
constexpr uint32_t field(uint32_t value, unsigned shift, uint32_t mask) {
  return (value << shift) & mask;
}

// The display mode library the deadlines read: dcn1_0_ip and dcn1_0_soc as
// dcn_bw_sync_calcs_and_dml leaves them.
display_mode_lib modeLibrary() {
  display_mode_lib library;
  std::memset(&library, 0, sizeof(library));
  library.ip.det_buffer_size_kbytes = kDetBufferKbytes;
  library.ip.dpte_buffer_size_in_pte_reqs_luma = kDpteBufferPteRequests;
  library.ip.min_vblank_lines = kMinVblankLines;
  library.ip.dppclk_delay_subtotal = kDppclkDelaySubtotal;
  library.ip.dispclk_delay_subtotal = kDispclkDelaySubtotal;
  library.soc.sr_exit_time_us = kSrExitUs;
  library.soc.sr_enter_plus_exit_time_us = kSrEnterPlusExitUs;
  library.soc.urgent_latency_us = kUrgentLatencyUs;
  library.soc.dram_clock_change_latency_us = kDramClockChangeLatencyUs;
  library.soc.vmm_page_size_bytes = static_cast<unsigned>(kVmmPageSize);
  return library;
}

// dcn10_soc_defaults with dcn_bw_update_from_pplib_fclks and _dcfclks applied for `levels`, into
// the calculation's voltage states (dcn_validate_bandwidth's bounding box).
void boundingBox(dcn_bw_internal_vars &v, const ClockLevels &levels) {
  float fabric[4];
  std::copy(std::begin(kFabricBandwidthGbps), std::end(kFabricBandwidthGbps), fabric);
  float controller[4];
  std::copy(std::begin(kDisplayControllerMhz), std::end(kDisplayControllerMhz), controller);
  auto channels = levels.channels ? static_cast<float>(levels.channels) : 2.0f;
  if (channels == 1) {
    // dcn10_resource_construct_fp's single-channel bandwidths.
    const float single[4] = {12.8f, 14.933f, 17.066f, 19.2f};
    std::copy(std::begin(single), std::end(single), fabric);
  }
  auto valid = [](const std::vector<uint32_t> &list) {
    return !list.empty() && std::ranges::none_of(list, [](uint32_t mhz) { return mhz == 0; });
  };
  // Each voltage state's level: the slowest for the lowest, and the last three for the others,
  // the first level where there are fewer. The lowest state's fabric bandwidth assumes 32 bytes a
  // fabric clock, the others the DRAM's.
  auto index = [](size_t count, unsigned state) -> size_t {
    auto back = size_t{4} - state;
    return (state != 0) && (count >= back) ? count - back : 0;
  };
  if (valid(levels.fabric)) {
    fabric[0] = 32 * (static_cast<float>(levels.fabric[0] * 1000) / 1000.0f) / 1000.0f;
    for (unsigned state = 1; state < 4; ++state) {
      auto mhz = static_cast<float>(levels.fabric[index(levels.fabric.size(), state)] * 1000);
      fabric[state] = channels * (mhz / 1000.0f) * ddr4_dram_factor_single_Channel / 1000.0f;
    }
  }
  if (valid(levels.displayController) && levels.displayController.size() >= 3) {
    for (unsigned state = 0; state < 4; ++state) {
      auto mhz = levels.displayController[index(levels.displayController.size(), state)];
      controller[state] = static_cast<float>(mhz * 1000) / 1000.0f;
    }
  }

  v.sr_exit_time = kSrExitUs;
  v.sr_enter_plus_exit_time = kSrEnterPlusExitUs;
  v.urgent_latency = kUrgentLatencyUs;
  v.write_back_latency = kWriteBackLatencyUs;
  v.percent_of_ideal_drambw_received_after_urg_latency = kPercentOfIdealDramBandwidth;
  v.dcfclkv_min0p65 = controller[0];
  v.dcfclkv_mid0p72 = controller[1];
  v.dcfclkv_nom0p8 = controller[2];
  v.dcfclkv_max0p9 = controller[3];
  v.max_dispclk_vmin0p65 = kMaxDisplayClockMhz[0];
  v.max_dispclk_vmid0p72 = kMaxDisplayClockMhz[1];
  v.max_dispclk_vnom0p8 = kMaxDisplayClockMhz[2];
  v.max_dispclk_vmax0p9 = kMaxDisplayClockMhz[3];
  v.max_dppclk_vmin0p65 = kMaxDppClockMhz[0];
  v.max_dppclk_vmid0p72 = kMaxDppClockMhz[1];
  v.max_dppclk_vnom0p8 = kMaxDppClockMhz[2];
  v.max_dppclk_vmax0p9 = kMaxDppClockMhz[3];
  v.socclk = kSocClockMhz;
  v.fabric_and_dram_bandwidth_vmin0p65 = fabric[0];
  v.fabric_and_dram_bandwidth_vmid0p72 = fabric[1];
  v.fabric_and_dram_bandwidth_vnom0p8 = fabric[2];
  v.fabric_and_dram_bandwidth_vmax0p9 = fabric[3];
  v.phyclkv_min0p65 = kPhyClockMhz[0];
  v.phyclkv_mid0p72 = kPhyClockMhz[1];
  v.phyclkv_nom0p8 = kPhyClockMhz[2];
  v.phyclkv_max0p9 = kPhyClockMhz[3];
  v.downspreading = kDownspreadingPercent;
  v.round_trip_ping_latency_cycles = kRoundTripPingLatencyCycles;
  v.urgent_out_of_order_return_per_channel = kUrgentOutOfOrderReturnPerChannel;
  v.number_of_channels = channels;
  v.vmm_page_size = kVmmPageSize;
  v.dram_clock_change_latency = kDramClockChangeLatencyUs;
  v.return_bus_width = kReturnBusWidth;

  v.rob_buffer_size_in_kbyte = 64;
  v.det_buffer_size_in_kbyte = kDetBufferKbytes;
  v.dpp_output_buffer_pixels = 2560;
  v.opp_output_buffer_lines = 1;
  v.pixel_chunk_size_in_kbyte = 8;
  v.pte_enable = dcn_bw_yes;
  v.pte_chunk_size = 2;
  v.meta_chunk_size = 2;
  v.writeback_chunk_size = 2;
  v.odm_capability = dcn_bw_no;
  v.dsc_capability = dcn_bw_no;
  v.line_buffer_size = 589824;
  v.is_line_buffer_bpp_fixed = dcn_bw_no;
  v.line_buffer_fixed_bpp = static_cast<float>(dcn_bw_na);
  v.max_line_buffer_lines = 12;
  v.writeback_luma_buffer_size = 12;
  v.writeback_chroma_buffer_size = 8;
  v.max_num_dpp = 4;
  v.max_num_writeback = 2;
  v.max_dchub_topscl_throughput = 4;
  v.max_pscl_tolb_throughput = 2;
  v.max_lb_tovscl_throughput = 4;
  v.max_vscl_tohscl_throughput = 4;
  v.max_hscl_ratio = 4;
  v.max_vscl_ratio = 4;
  v.max_hscl_taps = 8;
  v.max_vscl_taps = 8;
  v.under_scan_factor = 1.11f;
  v.pte_buffer_size_in_requests = kDpteBufferPteRequests;
  v.dispclk_ramping_margin = 1;
  v.max_inter_dcn_tile_repeaters = 8;
  v.can_vstartup_lines_exceed_vsync_plus_back_porch_lines_minus_one = dcn_bw_no;
  v.bug_forcing_luma_and_chroma_request_to_same_size_fixed = dcn_bw_no;

  v.voltage[5] = dcn_bw_no_support;
  v.voltage[4] = dcn_bw_v_max0p9;
  v.voltage[3] = dcn_bw_v_max0p9;
  v.voltage[2] = dcn_bw_v_nom0p8;
  v.voltage[1] = dcn_bw_v_mid0p72;
  v.voltage[0] = dcn_bw_v_min0p65;
  for (unsigned state = 0; state <= number_of_states_plus_one; ++state) {
    auto level = std::min(state, 3u);
    v.fabric_and_dram_bandwidth_per_state[state] = fabric[level];
    v.dcfclk_per_state[state] = controller[level];
    v.max_dispclk[state] = kMaxDisplayClockMhz[level];
    v.max_dppclk[state] = kMaxDppClockMhz[level];
    v.phyclk_per_state[state] = kPhyClockMhz[level];
  }
  v.synchronized_vblank = dcn_bw_no;
  v.ta_pscalculation = dcn_bw_override;
  v.allow_different_hratio_vratio = dcn_bw_yes;
}

// One display's plane as dcn_validate_bandwidth describes a pipe's: unscaled, 32-bit RGB, taken to
// allow DCC as an ARGB8888 surface does (dcc_support_pixel_format), a line buffer of 30 bits a
// pixel, and one tap each way, the chroma's forced to two as the spreadsheet needs.
void describePlane(dcn_bw_internal_vars &v, int k, const FetchedDisplay &display) {
  const auto &timing = display.timing;
  auto frontPorch = timing.verticalSyncOffset;
  v.underscan_output[k] = false;
  v.interlace_output[k] = false;
  v.htotal[k] = static_cast<float>(timing.horizontalTotal);
  v.vtotal[k] = static_cast<float>(timing.verticalTotal);
  v.vactive[k] = static_cast<float>(timing.height);
  v.v_sync_plus_back_porch[k] =
      static_cast<float>(timing.verticalTotal - timing.height - frontPorch);
  v.pixel_clock[k] = static_cast<float>(timing.pixelClockKhz * 10) / 10000.0f;
  v.viewport_height[k] = static_cast<float>(timing.height);
  v.viewport_width[k] = static_cast<float>(timing.width);
  v.scaler_rec_out_width[k] = static_cast<float>(timing.width);
  v.scaler_recout_height[k] = static_cast<float>(timing.height);
  v.dcc_enable[k] = dcn_bw_yes;
  v.source_pixel_format[k] = dcn_bw_rgb_sub_32;
  v.source_surface_mode[k] =
      display.tiling == SurfaceTiling::kLinear ? dcn_bw_sw_linear : dcn_bw_sw_64_kb_s_x;
  v.lb_bit_per_pixel[k] = 30;
  v.override_hta_ps[k] = 1;
  v.override_vta_ps[k] = 1;
  v.override_hta_pschroma[k] = 2;
  v.override_vta_pschroma[k] = 2;
  v.source_scan[k] = dcn_bw_hor;
  v.dcc_rate[k] = 1;
  v.output_format[k] = dcn_bw_444;
  v.output[k] = display.hdmi ? dcn_bw_hdmi : dcn_bw_dp;
  v.output_deep_color[k] = display.bits == 10 ? dcn_bw_encoder_10bpc : dcn_bw_encoder_8bpc;
}

// The plane's pipe as pipe_ctx_to_e2e_pipe_params describes it to the deadlines, with the global
// sync dcn_validate_bandwidth gave it, and the clocks dcn_bw_calc_rq_dlg_ttu adds. The vertical
// ready offset is left out, as amdgpu leaves it, and the scaler's initial phase is the 1.5 lines
// calculate_inits_and_viewports gives one tap at one-to-one.
display_e2e_pipe_params_st describePipe(const dcn_bw_internal_vars &v, int k,
                                        const FetchedDisplay &display, unsigned vstartup,
                                        unsigned vupdateOffset, unsigned vupdateWidth) {
  const auto &timing = display.timing;
  display_e2e_pipe_params_st input;
  std::memset(&input, 0, sizeof(input));
  auto &src = input.pipe.src;
  src.is_hsplit = false;
  src.dcc = 1;
  src.dcc_rate = 1;
  src.meta_pitch = display.metaPitch;
  src.source_scan = dm_horz;
  auto tiled = display.tiling != SurfaceTiling::kLinear;
  src.sw_mode = tiled ? dm_sw_64kb_s_x : dm_sw_linear;
  src.viewport_width = timing.width;
  src.viewport_height = timing.height;
  src.data_pitch = timing.width;
  src.data_pitch_c = timing.width;
  src.cur0_src_width = 128;
  src.cur0_bpp = 32;
  src.macro_tile_size = tiled ? dm_64k_tile : dm_4k_tile;
  src.source_format = dm_444_32;
  src.viewport_width_c = timing.width;
  src.viewport_height_c = timing.height;

  auto &scale = input.pipe.scale_ratio_depth;
  auto &taps = input.pipe.scale_taps;
  taps.htaps = 1;
  taps.vtaps = 1;
  taps.htaps_c = 1;
  taps.vtaps_c = 1;
  scale.hscl_ratio = 1;
  scale.vscl_ratio = 1;
  scale.hscl_ratio_c = 1;
  scale.vscl_ratio_c = 1;
  scale.vinit = 1.5;
  scale.vinit_c = 1.5;
  scale.lb_depth = 30;

  auto &dest = input.pipe.dest;
  auto frontPorch = timing.verticalSyncOffset;
  auto horizontalFrontPorch = timing.horizontalSyncOffset;
  dest.vactive = timing.height;
  dest.recout_width = timing.width;
  dest.recout_height = timing.height;
  dest.full_recout_width = timing.width;
  dest.full_recout_height = timing.height;
  dest.htotal = timing.horizontalTotal;
  dest.hblank_start = dest.htotal - horizontalFrontPorch;
  dest.hblank_end = dest.hblank_start - timing.width;
  dest.vtotal = timing.verticalTotal;
  dest.vblank_start = dest.vtotal - frontPorch;
  dest.vblank_end = dest.vblank_start - timing.height;
  dest.pixel_rate_mhz = static_cast<float>(timing.pixelClockKhz * 10) / 10000.0f;
  dest.vstartup_start = vstartup;
  dest.vupdate_offset = vupdateOffset;
  dest.vupdate_width = vupdateWidth;

  input.clks_cfg.dcfclk_mhz = v.dcfclk;
  input.clks_cfg.dispclk_mhz = v.dispclk;
  input.clks_cfg.dppclk_mhz = v.dppclk;
  input.clks_cfg.refclk_mhz = kReferenceMhz;
  input.clks_cfg.socclk_mhz = v.socclk;
  input.clks_cfg.voltage = v.voltage_level;
  input.dout.output_format = v.output_format[k] == dcn_bw_420 ? dm_420 : dm_444;
  input.dout.output_type = v.output[k] == dcn_bw_hdmi ? dm_hdmi : dm_dp;
  return input;
}

// The hub's registers from the deadlines, as hubp1_setup and hubp1_setup_interdependent write
// them; HUBPREQ_DEBUG_DB as hubp1_vready_workaround decides it from the global sync, against the
// vertical blank's end dcn_validate_bandwidth records, which is zero for a progressive mode.
std::vector<Schedule::Setting> hubSettings(const display_rq_regs_st &rq,
                                           const display_dlg_regs_st &dlg,
                                           const display_ttu_regs_st &ttu, unsigned vstartup,
                                           unsigned vreadyOffset, unsigned vupdateWidth,
                                           unsigned vupdateOffset, unsigned htotal) {
  auto requestSize = [](const display_data_rq_regs_st &plane) {
    return field(plane.swath_height, 0, 0x7) | field(plane.pte_row_height_linear, 4, 0x70) |
           field(plane.chunk_size, 8, 0x700) | field(plane.min_chunk_size, 11, 0x1800) |
           field(plane.meta_chunk_size, 16, 0x30000) |
           field(plane.min_meta_chunk_size, 18, 0xc0000) |
           field(plane.dpte_group_size, 20, 0x700000) | field(plane.mpte_group_size, 24, 0x7000000);
  };
  auto delivery = [](unsigned luma, unsigned chroma) {
    return field(luma, 0, 0x1fff) | field(chroma, 16, 0x1fff0000);
  };
  auto ttuControl = [](unsigned delivery, unsigned fixed, unsigned rampDisable) {
    return field(delivery, 0, 0x7fffff) | field(fixed, 24, 0xf000000) |
           field(rampDisable, 28, 0x10000000);
  };
  constexpr unsigned kVblankEnd = 0;
  auto lines = 2 * (vreadyOffset + vupdateWidth + vupdateOffset) / htotal;
  auto debug = kDebugHackModeDisable;
  if (vstartup - lines <= kVblankEnd) {
    debug |= kDebugVreadyFix;
  }

  return {
      {kHubpret0Control, field(rq.plane1_base_address, 0, kDetBufPlane1BaseMask),
       kDetBufPlane1BaseMask},
      {kExpansionMode, field(rq.drq_expansion_mode, 0, 0x3) | field(rq.crq_expansion_mode, 2, 0xc) |
                           field(rq.mrq_expansion_mode, 4, 0x30) |
                           field(rq.prq_expansion_mode, 6, 0xc0)},
      {kReqSizeConfig, requestSize(rq.rq_regs_l)},
      {kReqSizeConfigC, requestSize(rq.rq_regs_c)},
      {kBlankOffset0,
       field(dlg.refcyc_h_blank_end, 0, 0x1fff) | field(dlg.dlg_vblank_end, 16, 0x7fff0000)},
      {kBlankOffset1, field(dlg.min_dst_y_next_start, 0, 0x3ffff)},
      {kDstDimensions, field(dlg.refcyc_per_htotal, 0, 0x1fffff)},
      {kDstAfterScaler,
       field(dlg.refcyc_x_after_scaler, 0, 0x1fff) | field(dlg.dst_y_after_scaler, 16, 0x70000)},
      {kRefFreqToPixFreq, field(dlg.ref_freq_to_pix_freq, 0, 0x1fffff)},
      {kVblankParameters1, field(dlg.refcyc_per_pte_group_vblank_l, 0, 0x7fffff)},
      {kNomParameters0, field(dlg.dst_y_per_pte_row_nom_l, 0, 0x1ffff)},
      {kNomParameters1, field(dlg.refcyc_per_pte_group_nom_l, 0, 0x7fffff)},
      {kNomParameters4, field(dlg.dst_y_per_meta_row_nom_l, 0, 0x1ffff)},
      {kNomParameters5, field(dlg.refcyc_per_meta_chunk_nom_l, 0, 0x7fffff)},
      {kPerLineDelivery, delivery(dlg.refcyc_per_line_delivery_l, dlg.refcyc_per_line_delivery_c)},
      {kVblankParameters2, field(dlg.refcyc_per_pte_group_vblank_c, 0, 0x7fffff)},
      {kNomParameters2, field(dlg.dst_y_per_pte_row_nom_c, 0, 0x1ffff)},
      {kNomParameters3, field(dlg.refcyc_per_pte_group_nom_c, 0, 0x7fffff)},
      {kNomParameters6, field(dlg.dst_y_per_meta_row_nom_c, 0, 0x1ffff)},
      {kNomParameters7, field(dlg.refcyc_per_meta_chunk_nom_c, 0, 0x7fffff)},
      {kTtuQosWm,
       field(ttu.qos_level_low_wm, 0, 0x3fff) | field(ttu.qos_level_high_wm, 16, 0x3fff0000)},
      {kSurf0TtuCntl0,
       ttuControl(ttu.refcyc_per_req_delivery_l, ttu.qos_level_fixed_l, ttu.qos_ramp_disable_l)},
      {kSurf1TtuCntl0,
       ttuControl(ttu.refcyc_per_req_delivery_c, ttu.qos_level_fixed_c, ttu.qos_ramp_disable_c)},
      {kCur0TtuCntl0, ttuControl(ttu.refcyc_per_req_delivery_cur0, ttu.qos_level_fixed_cur0,
                                 ttu.qos_ramp_disable_cur0)},
      {kHubpreqDebugDb, debug, kDebugHackModeDisable | kDebugVreadyFix},
      {kPrefetchSettings,
       field(dlg.vratio_prefetch, 0, 0x1fffff) | field(dlg.dst_y_prefetch, 24, 0xff000000)},
      {kPrefetchSettingsC, field(dlg.vratio_prefetch_c, 0, 0x1fffff)},
      {kVblankParameters0,
       field(dlg.dst_y_per_vm_vblank, 0, 0x1f) | field(dlg.dst_y_per_row_vblank, 8, 0x3f00)},
      {kVblankParameters3, field(dlg.refcyc_per_meta_chunk_vblank_l, 0, 0x7fffff)},
      {kVblankParameters4, field(dlg.refcyc_per_meta_chunk_vblank_c, 0, 0x7fffff)},
      {kPerLineDeliveryPre,
       delivery(dlg.refcyc_per_line_delivery_pre_l, dlg.refcyc_per_line_delivery_pre_c)},
      {kSurf0TtuCntl1, field(ttu.refcyc_per_req_delivery_pre_l, 0, 0x7fffff)},
      {kSurf1TtuCntl1, field(ttu.refcyc_per_req_delivery_pre_c, 0, 0x7fffff)},
      {kCur0TtuCntl1, field(ttu.refcyc_per_req_delivery_pre_cur0, 0, 0x7fffff)},
      {kGlobalTtuCntl,
       field(ttu.min_ttu_vblank, 0, 0xffffff) | field(ttu.qos_level_flip, 28, 0xf0000000)},
  };
}

// Whether every display has a pipe of its own at the voltage level the calculation chose, with the
// DPP clock the display clock: display_pipe_configuration's choice.
bool onePipeEach(const dcn_bw_internal_vars &v) {
  if (v.dispclk_dppclk_ratio != 1) {
    return false;
  }
  for (int k = 0; k < v.number_of_active_planes; ++k) {
    if (v.dpp_per_plane[k] != 1.0f) {
      return false;
    }
  }
  return true;
}
} // namespace

Bandwidth calculateBandwidth(std::span<const FetchedDisplay> displays, const ClockLevels &levels) {
  Bandwidth result;
  if (displays.empty() || displays.size() > 4) {
    result.why = "the hub fetches for one to four displays";
    return result;
  }
  for (const auto &display : displays) {
    const auto &timing = display.timing;
    if (!timing.pixelClockKhz || !timing.width || !timing.height || timing.interlaced ||
        (timing.horizontalTotal <= timing.width + timing.horizontalSyncOffset) ||
        (timing.verticalTotal <= timing.height + timing.verticalSyncOffset)) {
      result.why = "a display's timing is not one the calculation takes";
      return result;
    }
  }

  // The calculation's state is large; it lives on the heap rather than the stack.
  auto state = std::make_unique<dcn_bw_internal_vars>();
  auto &v = *state;
  std::memset(&v, 0, sizeof(v));
  boundingBox(v, levels);
  auto count = static_cast<int>(displays.size());
  for (int k = 0; k < count; ++k) {
    describePlane(v, k, displays[static_cast<size_t>(k)]);
  }
  v.number_of_active_planes = count;

  scaler_settings_calculation(&v);
  // amdgpu splits a display alone across two pipes; this driver gives each display one. Where the
  // lowest level that supports the displays needs a display split, the next level is tried.
  for (;;) {
    mode_support_and_system_configuration(&v);
    if (v.voltage_level >= number_of_states_plus_one) {
      result.why = "no voltage level has the bandwidth for these displays";
      return result;
    }
    display_pipe_configuration(&v);
    if (onePipeEach(v)) {
      break;
    }
    if (v.voltage_level + 1 >= number_of_states_plus_one) {
      result.why = "a display needs two pipes at every voltage level";
      return result;
    }
    v.voltage_override_level = v.voltage_level + 1;
  }

  // The data fabric's bandwidth: what the displays consume, raised to a level's, and to the chosen
  // voltage level's (voltage_align_fclk).
  auto consumed = v.total_bandwidth_consumed_gbyte_per_second;
  if (consumed < v.fabric_and_dram_bandwidth_vmin0p65) {
    consumed = v.fabric_and_dram_bandwidth_vmin0p65;
  } else if (consumed < v.fabric_and_dram_bandwidth_vmid0p72) {
    consumed = v.fabric_and_dram_bandwidth_vmid0p72;
  } else if (consumed < v.fabric_and_dram_bandwidth_vnom0p8) {
    consumed = v.fabric_and_dram_bandwidth_vnom0p8;
  } else {
    consumed = v.fabric_and_dram_bandwidth_vmax0p9;
  }
  if (consumed < v.fabric_and_dram_bandwidth) {
    consumed = v.fabric_and_dram_bandwidth;
  }

  // The clocks, watermarks and each plane's global sync, and the displays' read bandwidth, which
  // the limit below is checked against.
  dispclkdppclkdcfclk_deep_sleep_prefetch_parameters_watermarks_and_performance_calculation(&v);

  const float watermarksUs[kWatermarkCount] = {
      v.urgent_watermark, v.ptemeta_urgent_watermark, v.stutter_enter_plus_exit_watermark,
      v.stutter_exit_watermark, v.dram_clock_change_watermark};
  for (unsigned index = 0; index < kWatermarkCount; ++index) {
    auto ns = static_cast<uint32_t>(watermarksUs[index] * 1000.0f);
    result.watermarkNs[index] = ns;
    auto counts = uint64_t{ns} * static_cast<uint32_t>(kReferenceMhz) / 1000;
    result.watermarks[index] = static_cast<uint32_t>(std::min<uint64_t>(counts, kWatermarkLimit));
  }

  result.fabricKhz = static_cast<uint32_t>(
      consumed * 1000000 / (ddr4_dram_factor_single_Channel * v.number_of_channels));
  if (consumed == v.fabric_and_dram_bandwidth_vmin0p65) {
    result.fabricKhz = static_cast<uint32_t>(consumed * 1000000 / 32);
  }
  result.deepSleepKhz = static_cast<uint32_t>(v.dcf_clk_deep_sleep * 1000);
  result.displayControllerKhz = static_cast<uint32_t>(v.dcfclk * 1000);
  result.displayClockKhz = std::max(static_cast<uint32_t>(v.dispclk * 1000), kMinDisplayClockKhz);
  result.dppClockKhz = result.displayClockKhz / static_cast<uint32_t>(v.dispclk_dppclk_ratio);
  result.voltageLevel = static_cast<unsigned>(v.voltage_level);

  // dcn_bw_calc_rq_dlg_ttu for each display's pipe: the flip bandwidth left over, the watermarks
  // and extra latency, then the requests and deadlines.
  float activeBandwidth = 0;
  float prefetchBandwidth = 0;
  int flipBytes = 0;
  for (int k = 0; k < number_of_planes; ++k) {
    activeBandwidth += v.read_bandwidth[k];
    prefetchBandwidth += v.prefetch_bandwidth[k];
    flipBytes += static_cast<int>(v.total_immediate_flip_bytes[k]);
  }
  display_dlg_sys_params_st system;
  std::memset(&system, 0, sizeof(system));
  system.total_flip_bw = v.return_bw - dcn_bw_max2(activeBandwidth, prefetchBandwidth);
  if (system.total_flip_bw < 0.0f) {
    system.total_flip_bw = 0;
  }
  system.t_mclk_wm_us = v.dram_clock_change_watermark;
  system.t_sr_wm_us = v.stutter_enter_plus_exit_watermark;
  system.t_urg_wm_us = v.urgent_watermark;
  system.t_extra_us = v.urgent_extra_latency;
  system.deepsleep_dcfclk_mhz = v.dcf_clk_deep_sleep;
  system.total_flip_bytes = static_cast<unsigned>(flipBytes);

  auto library = modeLibrary();
  for (int k = 0; k < count; ++k) {
    const auto &display = displays[static_cast<size_t>(k)];
    Schedule schedule;
    auto vupdateWidth = static_cast<unsigned>(v.v_update_width_pix[k]);
    auto vupdateOffset = static_cast<unsigned>(v.v_update_offset_pix[k]);
    auto vreadyOffset = static_cast<unsigned>(v.v_ready_offset_pix[k]);
    auto vstartup = static_cast<unsigned>(v.v_startup[k]);

    auto input = describePipe(v, k, display, vstartup, vupdateOffset, vupdateWidth);
    display_rq_params_st request;
    display_rq_regs_st requestRegisters;
    display_dlg_regs_st deadlines;
    display_ttu_regs_st urgency;
    std::memset(&request, 0, sizeof(request));
    std::memset(&requestRegisters, 0, sizeof(requestRegisters));
    std::memset(&deadlines, 0, sizeof(deadlines));
    std::memset(&urgency, 0, sizeof(urgency));
    dml1_rq_dlg_get_rq_params(&library, &request, &input.pipe.src);
    dml1_extract_rq_regs(&library, &requestRegisters, &request);
    dml1_rq_dlg_get_dlg_params(&library, &deadlines, &urgency, &request.dlg, &system, &input, true,
                               true, v.pte_enable == dcn_bw_yes, false);
    // A surface without a chroma plane has no chroma PTE groups, and the deadlines divide by
    // their count: the infinity or NaN that gives converts to 0 on x86, where amdgpu and this
    // driver run, and to other values elsewhere. Written as 0 here, so the result is the same on
    // the build machine.
    if (!request.dlg.rq_c.dpte_groups_per_row_ub) {
      deadlines.refcyc_per_pte_group_vblank_c = 0;
      deadlines.refcyc_per_pte_group_nom_c = 0;
    }

    schedule.hub = hubSettings(requestRegisters, deadlines, urgency, vstartup, vreadyOffset,
                               vupdateWidth, vupdateOffset, display.timing.horizontalTotal);
    schedule.vstartup = vstartup & 0x3ff;
    schedule.vupdate = (vupdateOffset & 0xffff) | ((vupdateWidth << 16) & 0x3ff0000);
    schedule.vready = vreadyOffset & 0xffff;

    // dcn10_get_vupdate_offset_from_vsync, with the front porch at least a line.
    const auto &timing = display.timing;
    auto frontPorch = std::max(timing.verticalSyncOffset, 1u);
    auto blankEnd = static_cast<int>(timing.verticalTotal - (timing.height + frontPorch));
    auto line = blankEnd - static_cast<int>(vstartup) + 1;
    schedule.verticalInterrupt2 = static_cast<uint32_t>(std::max(line, 0));
    result.pipes.push_back(std::move(schedule));
  }

  // The share of the fastest fabric bandwidth displays may take, so they leave the rest of the
  // system enough.
  auto limit = kPercentDisplayBandwidthLimit * v.fabric_and_dram_bandwidth_vmax0p9;
  if (v.total_data_read_bandwidth / 1000.0f >= limit) {
    result.why = "the displays would take more than the fabric bandwidth they may";
    result.pipes.clear();
    return result;
  }
  result.supported = true;
  return result;
}

Bandwidth covering(const Bandwidth &first, const Bandwidth &second) {
  auto result = first;
  result.voltageLevel = std::max(first.voltageLevel, second.voltageLevel);
  result.displayClockKhz = std::max(first.displayClockKhz, second.displayClockKhz);
  result.dppClockKhz = std::max(first.dppClockKhz, second.dppClockKhz);
  result.displayControllerKhz = std::max(first.displayControllerKhz, second.displayControllerKhz);
  result.deepSleepKhz = std::max(first.deepSleepKhz, second.deepSleepKhz);
  result.fabricKhz = std::max(first.fabricKhz, second.fabricKhz);
  for (unsigned index = 0; index < kWatermarkCount; ++index) {
    result.watermarkNs[index] = std::max(first.watermarkNs[index], second.watermarkNs[index]);
    result.watermarks[index] = std::max(first.watermarks[index], second.watermarks[index]);
  }
  return result;
}
} // namespace desktop::amdgpu
