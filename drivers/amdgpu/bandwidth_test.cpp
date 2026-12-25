/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The display engine's bandwidth and deadlines, checked against amdgpu's
 *   Desktop Drivers
 **********************************************************/
#include "bandwidth.h"

#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <tuple>

using namespace desktop;
using namespace desktop::amdgpu;

namespace {
int failures = 0;

void check(const std::string &what, bool held) {
  if (!held) {
    printf("%s\n", what.c_str());
    ++failures;
  }
}

void same(const std::string &what, uint32_t got, uint32_t wanted) {
  if (got != wanted) {
    printf("%s: %x, wanted %x\n", what.c_str(), got, wanted);
    ++failures;
  }
}

// The laptop's panel and the Dell U2515H on its HDMI port, as their EDIDs describe them.
display::Timing panel() {
  display::Timing timing;
  timing.pixelClockKhz = 138'650;
  timing.width = 1920;
  timing.height = 1080;
  timing.horizontalTotal = 2080;
  timing.verticalTotal = 1111;
  timing.horizontalSyncOffset = 48;
  timing.horizontalSyncWidth = 32;
  timing.verticalSyncOffset = 3;
  timing.verticalSyncWidth = 5;
  return timing;
}

display::Timing monitor() {
  display::Timing timing;
  timing.pixelClockKhz = 241'500;
  timing.width = 2560;
  timing.height = 1440;
  timing.horizontalTotal = 2720;
  timing.verticalTotal = 1481;
  timing.horizontalSyncOffset = 48;
  timing.horizontalSyncWidth = 32;
  timing.verticalSyncOffset = 3;
  timing.verticalSyncWidth = 5;
  timing.horizontalSyncPositive = true;
  return timing;
}

// The SMU's levels on the laptop, as the driver logs them.
ClockLevels laptop() {
  ClockLevels levels;
  levels.fabric = {400, 933, 1067, 1200};
  levels.displayController = {300, 600, 626, 654};
  levels.channels = 1;
  return levels;
}

// A field of the hub's registers as amdgpu's DTN log names it.
struct Field {
  const char *name;
  const char *reg;
  unsigned shift;
  uint32_t mask;
};

constexpr Field kFields[] = {
    {"drq_exp_m", "HUBPREQ0_DCN_EXPANSION_MODE", 0, 0x3},
    {"crq_exp_m", "HUBPREQ0_DCN_EXPANSION_MODE", 2, 0x3},
    {"mrq_exp_m", "HUBPREQ0_DCN_EXPANSION_MODE", 4, 0x3},
    {"prq_exp_m", "HUBPREQ0_DCN_EXPANSION_MODE", 6, 0x3},
    {"plane1_ba", "HUBPRET0_HUBPRET_CONTROL", 0, 0xfff},
    {"chunk_s", "HUBP0_DCHUBP_REQ_SIZE_CONFIG", 8, 0x7},
    {"min_chu_s", "HUBP0_DCHUBP_REQ_SIZE_CONFIG", 11, 0x3},
    {"meta_ch_s", "HUBP0_DCHUBP_REQ_SIZE_CONFIG", 16, 0x3},
    {"min_m_c_s", "HUBP0_DCHUBP_REQ_SIZE_CONFIG", 18, 0x3},
    {"dpte_gr_s", "HUBP0_DCHUBP_REQ_SIZE_CONFIG", 20, 0x7},
    {"mpte_gr_s", "HUBP0_DCHUBP_REQ_SIZE_CONFIG", 24, 0x7},
    {"swath_hei", "HUBP0_DCHUBP_REQ_SIZE_CONFIG", 0, 0x7},
    {"pte_row_h", "HUBP0_DCHUBP_REQ_SIZE_CONFIG", 4, 0x7},
    {"rc_hbe", "HUBPREQ0_BLANK_OFFSET_0", 0, 0x1fff},
    {"dlg_vbe", "HUBPREQ0_BLANK_OFFSET_0", 16, 0x7fff},
    {"min_d_y_n", "HUBPREQ0_BLANK_OFFSET_1", 0, 0x3ffff},
    {"rc_per_ht", "HUBPREQ0_DST_DIMENSIONS", 0, 0x1fffff},
    {"rc_x_a_s", "HUBPREQ0_DST_AFTER_SCALER", 0, 0x1fff},
    {"dst_y_a_s", "HUBPREQ0_DST_AFTER_SCALER", 16, 0x7},
    {"dst_y_pf", "HUBPREQ0_PREFETCH_SETTINS", 24, 0xff},
    {"dst_y_vvb", "HUBPREQ0_VBLANK_PARAMETERS_0", 0, 0x1f},
    {"dst_y_rvb", "HUBPREQ0_VBLANK_PARAMETERS_0", 8, 0x3f},
    {"rf_pix_fq", "HUBPREQ0_REF_FREQ_TO_PIX_FREQ", 0, 0x1fffff},
    {"vratio_pf", "HUBPREQ0_PREFETCH_SETTINS", 0, 0x1fffff},
    {"vrat_pf_c", "HUBPREQ0_PREFETCH_SETTINS_C", 0, 0x1fffff},
    {"rc_pg_vbl", "HUBPREQ0_VBLANK_PARAMETERS_1", 0, 0x7fffff},
    {"rc_pg_vbc", "HUBPREQ0_VBLANK_PARAMETERS_2", 0, 0x7fffff},
    {"rc_mc_vbl", "HUBPREQ0_VBLANK_PARAMETERS_3", 0, 0x7fffff},
    {"rc_mc_vbc", "HUBPREQ0_VBLANK_PARAMETERS_4", 0, 0x7fffff},
    {"pr_nom_l", "HUBPREQ0_NOM_PARAMETERS_0", 0, 0x1ffff},
    {"pr_nom_c", "HUBPREQ0_NOM_PARAMETERS_2", 0, 0x1ffff},
    {"rc_pg_nl", "HUBPREQ0_NOM_PARAMETERS_1", 0, 0x7fffff},
    {"rc_pg_nc", "HUBPREQ0_NOM_PARAMETERS_3", 0, 0x7fffff},
    {"mr_nom_l", "HUBPREQ0_NOM_PARAMETERS_4", 0, 0x1ffff},
    {"mr_nom_c", "HUBPREQ0_NOM_PARAMETERS_6", 0, 0x1ffff},
    {"rc_mc_nl", "HUBPREQ0_NOM_PARAMETERS_5", 0, 0x7fffff},
    {"rc_mc_nc", "HUBPREQ0_NOM_PARAMETERS_7", 0, 0x7fffff},
    {"rc_ld_pl", "HUBPREQ0_PER_LINE_DELIVERY_PRE", 0, 0x1fff},
    {"rc_ld_pc", "HUBPREQ0_PER_LINE_DELIVERY_PRE", 16, 0x1fff},
    {"rc_ld_l", "HUBPREQ0_PER_LINE_DELIVERY", 0, 0x1fff},
    {"rc_ld_c", "HUBPREQ0_PER_LINE_DELIVERY", 16, 0x1fff},
    {"qos_ll_wm", "HUBPREQ0_DCN_TTU_QOS_WM", 0, 0x3fff},
    {"qos_lh_wm", "HUBPREQ0_DCN_TTU_QOS_WM", 16, 0x3fff},
    {"mn_ttu_vb", "HUBPREQ0_DCN_GLOBAL_TTU_CNTL", 0, 0xffffff},
    {"qos_l_flp", "HUBPREQ0_DCN_GLOBAL_TTU_CNTL", 28, 0xf},
    {"rc_rd_p_l", "HUBPREQ0_DCN_SURF0_TTU_CNTL1", 0, 0x7fffff},
    {"rc_rd_l", "HUBPREQ0_DCN_SURF0_TTU_CNTL0", 0, 0x7fffff},
    {"rc_rd_p_c", "HUBPREQ0_DCN_SURF1_TTU_CNTL1", 0, 0x7fffff},
    {"rc_rd_c", "HUBPREQ0_DCN_SURF1_TTU_CNTL0", 0, 0x7fffff},
    {"qos_lf_l", "HUBPREQ0_DCN_SURF0_TTU_CNTL0", 24, 0xf},
    {"qos_rds_l", "HUBPREQ0_DCN_SURF0_TTU_CNTL0", 28, 0x1},
    {"qos_lf_c", "HUBPREQ0_DCN_SURF1_TTU_CNTL0", 24, 0xf},
    {"qos_rds_c", "HUBPREQ0_DCN_SURF1_TTU_CNTL0", 28, 0x1},
};

// Checks `schedule`'s hub registers against a DTN log's row for its pipe: the fields in `fields`
// order, as the log prints them.
void compareDtn(const std::string &what, const Schedule &schedule,
                const std::map<std::string, uint32_t> &wanted) {
  for (const auto &[name, value] : wanted) {
    const Field *found = nullptr;
    for (const auto &field : kFields) {
      if (name == field.name) {
        found = &field;
      }
    }
    if (!found) {
      check(what + ": no field " + name, false);
      continue;
    }
    const Schedule::Setting *setting = nullptr;
    for (const auto &each : schedule.hub) {
      if (!std::strcmp(each.reg.name, found->reg)) {
        setting = &each;
      }
    }
    if (!setting) {
      check(what + ": no register " + found->reg, false);
      continue;
    }
    same(what + " " + name, (setting->value >> found->shift) & found->mask, value);
  }
}

// What the request and deadline columns of both lit pipes have in common in every capture.
std::map<std::string, uint32_t> requests(uint32_t swathHeight) {
  return {{"drq_exp_m", 2}, {"prq_exp_m", 1}, {"mrq_exp_m", 1}, {"crq_exp_m", 1},
          {"plane1_ba", 0}, {"chunk_s", 3},   {"min_chu_s", 3}, {"meta_ch_s", 1},
          {"min_m_c_s", 3}, {"dpte_gr_s", 5}, {"mpte_gr_s", 5}, {"swath_hei", swathHeight},
          {"pte_row_h", 0}};
}

// The DTN log's watermarks are the registers' values converted back to nanoseconds at 48 MHz;
// these are the registers' values.
void compareWatermarks(const std::string &what, const Bandwidth &bandwidth,
                       const uint32_t (&wanted)[kWatermarkCount]) {
  const char *names[kWatermarkCount] = {"urgent", "PTE and meta urgent", "self refresh enter",
                                        "self refresh exit", "DRAM clock change"};
  for (unsigned index = 0; index < kWatermarkCount; ++index) {
    same(what + " " + names[index] + " watermark", bandwidth.watermarks[index], wanted[index]);
  }
}

// What amdgpu computed for both displays in each capture: the same clocks.
void compareClocks(const std::string &what, const Bandwidth &bandwidth) {
  same(what + " voltage level", bandwidth.voltageLevel, 0);
  same(what + " display clock", bandwidth.displayClockKhz, 245'134);
  same(what + " DPP clock", bandwidth.dppClockKhz, 245'134);
  same(what + " display controller clock", bandwidth.displayControllerKhz, 300'000);
  same(what + " deep sleep floor", bandwidth.deepSleepKhz, 16'603);
  same(what + " fabric clock", bandwidth.fabricKhz, 400'000);
  same(what + " display clock asked for", megahertzFor(bandwidth.displayClockKhz), 246);
  same(what + " deep sleep asked for", megahertzFor(bandwidth.deepSleepKhz), 17);
}

// The console capture (run1-console): both displays lit on linear surfaces. The monitor's pipe is
// checked whole against what amdgpu wrote for it in the trace (lines 35966-36011), the panel's
// against the DTN log.
void linearSurfaces() {
  const FetchedDisplay displays[] = {
      {panel(), false, SurfaceTiling::kLinear, 0},
      {monitor(), true, SurfaceTiling::kLinear, 0},
  };
  auto bandwidth = calculateBandwidth(displays, laptop());
  check("the console capture's displays are supported: " + bandwidth.why, bandwidth.supported);
  if (!bandwidth.supported || bandwidth.pipes.size() != 2) {
    return;
  }
  compareClocks("console:", bandwidth);
  const uint32_t watermarks[kWatermarkCount] = {0x14d, 0x2cd, 0x41d, 0x3da, 0x47d};
  compareWatermarks("console:", bandwidth, watermarks);

  struct Written {
    const char *name;
    uint32_t value;
  };
  // hubp1_setup's writes, in order; HUBPRET_CONTROL's crossbar bits are the pixel format's, and
  // HUBPREQ_DEBUG_DB's the vready workaround's two.
  const Written trace[] = {
      {"HUBPRET0_HUBPRET_CONTROL", 0x00e40000},
      {"HUBPREQ0_DCN_EXPANSION_MODE", 0x00000056},
      {"HUBP0_DCHUBP_REQ_SIZE_CONFIG", 0x055d1b00},
      {"HUBP0_DCHUBP_REQ_SIZE_CONFIG_C", 0},
      {"HUBPREQ0_BLANK_OFFSET_0", 0x00260016},
      {"HUBPREQ0_BLANK_OFFSET_1", 0x00001721},
      {"HUBPREQ0_DST_DIMENSIONS", 0x00021c9f},
      {"HUBPREQ0_DST_AFTER_SCALER", 0x00000019},
      {"HUBPREQ0_REF_FREQ_TO_PIX_FREQ", 0x0001970e},
      {"HUBPREQ0_VBLANK_PARAMETERS_1", 0x00000195},
      {"HUBPREQ0_NOM_PARAMETERS_0", 0x00000200},
      {"HUBPREQ0_NOM_PARAMETERS_1", 0x00010e4f},
      {"HUBPREQ0_NOM_PARAMETERS_4", 0x00000020},
      {"HUBPREQ0_NOM_PARAMETERS_5", 0x000010e4},
      {"HUBPREQ0_PER_LINE_DELIVERY", 0x000001fc},
      {"HUBPREQ0_VBLANK_PARAMETERS_2", 0},
      {"HUBPREQ0_NOM_PARAMETERS_2", 0},
      {"HUBPREQ0_NOM_PARAMETERS_3", 0},
      {"HUBPREQ0_NOM_PARAMETERS_6", 0x00000020},
      {"HUBPREQ0_NOM_PARAMETERS_7", 0},
      {"HUBPREQ0_DCN_TTU_QOS_WM", 0x08720000},
      {"HUBPREQ0_DCN_SURF0_TTU_CNTL0", 0x080031a4},
      {"HUBPREQ0_DCN_SURF1_TTU_CNTL0", 0x08000000},
      {"HUBPREQ0_DCN_CUR0_TTU_CNTL0", 0x080032e1},
      {"HUBP0_HUBPREQ_DEBUG_DB", 0x00000100},
      {"HUBPREQ0_PREFETCH_SETTINS", 0x2a080000},
      {"HUBPREQ0_PREFETCH_SETTINS_C", 0x00080000},
      {"HUBPREQ0_VBLANK_PARAMETERS_0", 0x00000301},
      {"HUBPREQ0_VBLANK_PARAMETERS_3", 0x00000195},
      {"HUBPREQ0_VBLANK_PARAMETERS_4", 0x00000195},
      {"HUBPREQ0_PER_LINE_DELIVERY_PRE", 0x000001fc},
      {"HUBPREQ0_DCN_SURF0_TTU_CNTL1", 0x000031a4},
      {"HUBPREQ0_DCN_SURF1_TTU_CNTL1", 0},
      {"HUBPREQ0_DCN_CUR0_TTU_CNTL1", 0x000032e1},
      {"HUBPREQ0_DCN_GLOBAL_TTU_CNTL", 0xe00004c3},
  };
  const auto &pipe = bandwidth.pipes[1];
  same("console: the monitor's hub writes", static_cast<uint32_t>(pipe.hub.size()),
       static_cast<uint32_t>(std::size(trace)));
  for (size_t index = 0; index < std::min(pipe.hub.size(), std::size(trace)); ++index) {
    const auto &setting = pipe.hub[index];
    check(std::string("console: the monitor's hub write ") + std::to_string(index) + " is " +
              trace[index].name,
          !std::strcmp(setting.reg.name, trace[index].name));
    same(std::string("console: the monitor's ") + setting.reg.name, setting.value,
         trace[index].value & setting.mask);
  }
  same("console: the monitor's OTG_VSTARTUP_PARAM", pipe.vstartup, 0x0000000d);
  same("console: the monitor's OTG_VUPDATE_PARAM", pipe.vupdate, 0x00fe02a8);
  same("console: the monitor's OTG_VREADY_PARAM", pipe.vready, 0x00000154);
  same("console: the monitor's second vertical interrupt", pipe.verticalInterrupt2, 0x1a);

  auto panelRow = requests(0);
  panelRow.merge(std::map<std::string, uint32_t>{
      {"rc_hbe", 0x26},      {"dlg_vbe", 0x1c},      {"min_d_y_n", 0x1156},  {"rc_per_ht", 0x2d016},
      {"rc_x_a_s", 0x19},    {"dst_y_a_s", 0},       {"dst_y_pf", 0x2d},     {"dst_y_vvb", 1},
      {"dst_y_rvb", 3},      {"rf_pix_fq", 0x2c502}, {"vratio_pf", 0x80000}, {"vrat_pf_c", 0x80000},
      {"rc_pg_vbl", 0x21c},  {"rc_pg_vbc", 0},       {"rc_mc_vbl", 0x21c},   {"rc_mc_vbc", 0x21c},
      {"pr_nom_l", 0x200},   {"pr_nom_c", 0},        {"rc_pg_nl", 0x1680b},  {"rc_pg_nc", 0},
      {"mr_nom_l", 0x20},    {"mr_nom_c", 0x20},     {"rc_mc_nl", 0x1680},   {"rc_mc_nc", 0},
      {"rc_ld_pl", 0x298},   {"rc_ld_pc", 0},        {"rc_ld_l", 0x298},     {"rc_ld_c", 0},
      {"qos_ll_wm", 0},      {"qos_lh_wm", 0xb40},   {"mn_ttu_vb", 0x4c3},   {"qos_l_flp", 0xe},
      {"rc_rd_p_l", 0x55c4}, {"rc_rd_l", 0x55c4},    {"rc_rd_p_c", 0},       {"rc_rd_c", 0},
      {"qos_lf_l", 8},       {"qos_rds_l", 0},       {"qos_lf_c", 8},        {"qos_rds_c", 0},
  });
  compareDtn("console: the panel's", bandwidth.pipes[0], panelRow);
}

// The Hyprland capture (run2-hyprland/session): both displays lit on 64K_S_X surfaces with DCC
// metadata, whose pitches the DRM state gives, checked against the DTN log.
void compressedSurfaces() {
  const FetchedDisplay displays[] = {
      {panel(), false, SurfaceTiling::kCompressed, 2048},
      {monitor(), true, SurfaceTiling::kCompressed, 2560},
  };
  auto bandwidth = calculateBandwidth(displays, laptop());
  check("the Hyprland capture's displays are supported: " + bandwidth.why, bandwidth.supported);
  if (!bandwidth.supported || bandwidth.pipes.size() != 2) {
    return;
  }
  compareClocks("Hyprland:", bandwidth);
  // 9.750, 17.750, 24.750, 23.354 and 26.750 us.
  const uint32_t watermarks[kWatermarkCount] = {468, 852, 1188, 1121, 1284};
  compareWatermarks("Hyprland:", bandwidth, watermarks);

  auto panelRow = requests(3);
  panelRow.merge(std::map<std::string, uint32_t>{
      {"rc_hbe", 0x26},     {"dlg_vbe", 0x1c},      {"min_d_y_n", 0x1157},  {"rc_per_ht", 0x2d016},
      {"rc_x_a_s", 0x19},   {"dst_y_a_s", 0},       {"dst_y_pf", 0x2d},     {"dst_y_vvb", 1},
      {"dst_y_rvb", 3},     {"rf_pix_fq", 0x2c502}, {"vratio_pf", 0xbb512}, {"vrat_pf_c", 0x80000},
      {"rc_pg_vbl", 0x21c}, {"rc_pg_vbc", 0},       {"rc_mc_vbl", 0x10e},   {"rc_mc_vbc", 0x10e},
      {"pr_nom_l", 0x200},  {"pr_nom_c", 0},        {"rc_pg_nl", 0x1680b},  {"rc_pg_nc", 0},
      {"mr_nom_l", 0x100},  {"mr_nom_c", 0x100},    {"rc_mc_nl", 0x5a02},   {"rc_mc_nc", 0},
      {"rc_ld_pl", 0xbc},   {"rc_ld_pc", 0},        {"rc_ld_l", 0x298},     {"rc_ld_c", 0},
      {"qos_ll_wm", 0},     {"qos_lh_wm", 0xb40},   {"mn_ttu_vb", 0x54a},   {"qos_l_flp", 0xe},
      {"rc_rd_p_l", 0x31e}, {"rc_rd_l", 0xb08},     {"rc_rd_p_c", 0},       {"rc_rd_c", 0},
      {"qos_lf_l", 8},      {"qos_rds_l", 0},       {"qos_lf_c", 8},        {"qos_rds_c", 0},
  });
  compareDtn("Hyprland: the panel's", bandwidth.pipes[0], panelRow);

  auto monitorRow = requests(3);
  monitorRow.merge(std::map<std::string, uint32_t>{
      {"rc_hbe", 0x16},     {"dlg_vbe", 0x26},      {"min_d_y_n", 0x1722},  {"rc_per_ht", 0x21c9f},
      {"rc_x_a_s", 0x19},   {"dst_y_a_s", 0},       {"dst_y_pf", 0x2a},     {"dst_y_vvb", 1},
      {"dst_y_rvb", 3},     {"rf_pix_fq", 0x1970e}, {"vratio_pf", 0xca1af}, {"vrat_pf_c", 0x80000},
      {"rc_pg_vbl", 0xca},  {"rc_pg_vbc", 0},       {"rc_mc_vbl", 0x87},    {"rc_mc_vbc", 0x87},
      {"pr_nom_l", 0x200},  {"pr_nom_c", 0},        {"rc_pg_nl", 0x8727},   {"rc_pg_nc", 0},
      {"mr_nom_l", 0x100},  {"mr_nom_c", 0x100},    {"rc_mc_nl", 0x2d0d},   {"rc_mc_nc", 0},
      {"rc_ld_pl", 0xfb},   {"rc_ld_pc", 0},        {"rc_ld_l", 0x1fc},     {"rc_ld_c", 0},
      {"qos_ll_wm", 0},     {"qos_lh_wm", 0x872},   {"mn_ttu_vb", 0x54a},   {"qos_l_flp", 0xe},
      {"rc_rd_p_l", 0x31f}, {"rc_rd_l", 0x657},     {"rc_rd_p_c", 0},       {"rc_rd_c", 0},
      {"qos_lf_l", 8},      {"qos_rds_l", 0},       {"qos_lf_c", 8},        {"qos_rds_c", 0},
  });
  compareDtn("Hyprland: the monitor's", bandwidth.pipes[1], monitorRow);
}

// Modes no capture covers, which should be supported on a pipe each: the panel beside 4K monitors
// at 30 and 60 Hz, the second needing a higher voltage level than one display alone would, and the
// panel alone.
void otherModes() {
  display::Timing uhd30;
  uhd30.pixelClockKhz = 297'000;
  uhd30.width = 3840;
  uhd30.height = 2160;
  uhd30.horizontalTotal = 4400;
  uhd30.verticalTotal = 2250;
  uhd30.horizontalSyncOffset = 176;
  uhd30.horizontalSyncWidth = 88;
  uhd30.verticalSyncOffset = 8;
  uhd30.verticalSyncWidth = 10;
  auto uhd60 = uhd30;
  uhd60.pixelClockKhz = 594'000;

  for (const auto &[name, timing] :
       {std::pair{"3840x2160 at 30 Hz", uhd30}, std::pair{"3840x2160 at 60 Hz", uhd60}}) {
    const FetchedDisplay displays[] = {
        {panel(), false, SurfaceTiling::kLinear, 0},
        {timing, true, SurfaceTiling::kLinear, 0},
    };
    auto bandwidth = calculateBandwidth(displays, laptop());
    check(std::string("the panel beside ") + name + " is supported: " + bandwidth.why,
          bandwidth.supported);
    if (bandwidth.supported) {
      check(std::string("the panel beside ") + name + " has a display clock past its pixel clock",
            bandwidth.displayClockKhz > timing.pixelClockKhz);
      check(std::string("the panel beside ") + name + " runs the DPP at the display clock",
            bandwidth.dppClockKhz == bandwidth.displayClockKhz);
      check(std::string("the panel beside ") + name + " has two pipes",
            bandwidth.pipes.size() == 2);
    }
  }

  // HDMI's deep color takes a faster symbol clock, which needs no more of the hub.
  {
    const FetchedDisplay displays[] = {
        {panel(), false, SurfaceTiling::kLinear, 0},
        {uhd30, true, SurfaceTiling::kLinear, 0, 10},
    };
    auto bandwidth = calculateBandwidth(displays, laptop());
    check("the panel beside 3840x2160 at 30 Hz at 10 bits a component is supported: " +
              bandwidth.why,
          bandwidth.supported);
  }

  // The panel alone, as the driver lights it after starting with the lid closed, in each layout:
  // no capture has it, since amdgpu splits a display alone across two pipes.
  for (auto [tiling, name, metaPitch] :
       {std::tuple{SurfaceTiling::kLinear, "linear", 0u},
        std::tuple{SurfaceTiling::kTiled, "tiled", 0u},
        std::tuple{SurfaceTiling::kCompressed, "compressed", 2048u}}) {
    const FetchedDisplay alone[] = {{panel(), false, tiling, metaPitch}};
    auto bandwidth = calculateBandwidth(alone, laptop());
    auto layout = std::string(name);
    check("the panel alone, " + layout + ", is supported: " + bandwidth.why, bandwidth.supported);
    if (bandwidth.supported) {
      check("the panel alone, " + layout + ", is at the lowest voltage level",
            bandwidth.voltageLevel == 0);
      check("the panel alone, " + layout + ", has one pipe", bandwidth.pipes.size() == 1);
      check("the panel alone, " + layout + ", has a display clock past its pixel clock",
            bandwidth.displayClockKhz > panel().pixelClockKhz);
    }
  }

  display::Timing broken = panel();
  broken.horizontalTotal = broken.width;
  const FetchedDisplay displays[] = {{broken, false, SurfaceTiling::kLinear, 0}};
  check("a timing without a blank is refused", !calculateBandwidth(displays, laptop()).supported);
}
} // namespace

int main() {
  linearSurfaces();
  compressedSurfaces();
  otherModes();
  if (failures) {
    printf("%d failed\n", failures);
    return 1;
  }
  printf("AMD GPU display bandwidth: all passed\n");
  return 0;
}
