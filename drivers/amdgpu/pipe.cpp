/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU display pipes past the first
 *   Desktop Drivers
 **********************************************************/
#include "pipe.h"

#include "modeset.h"
#include "panel.h"
#include "smu.h"

#include <base/log.h>
#include <base/timer.h>
#include <unistd.h>

namespace desktop::amdgpu {
namespace {

// The hub's registers as amdgpu wrote them for the laptop's 2560x1440 monitor on pipe 1 beside the
// panel on pipe 0, for a linear surface, in the console capture (run1-console, trace lines
// 35966-36011), in hubp1_setup's order.
const Schedule::Setting kMonitorHub[] = {
    {{Block::kDce, 2, 0x05e0, "HUBPRET0_HUBPRET_CONTROL"}, 0x00e40000},
    {{Block::kDce, 2, 0x059b, "HUBPREQ0_DCN_EXPANSION_MODE"}, 0x00000056},
    {{Block::kDce, 2, 0x0564, "HUBP0_DCHUBP_REQ_SIZE_CONFIG"}, 0x055d1b00},
    {{Block::kDce, 2, 0x0565, "HUBP0_DCHUBP_REQ_SIZE_CONFIG_C"}, 0x00000000},
    {{Block::kDce, 2, 0x05b6, "HUBPREQ0_BLANK_OFFSET_0"}, 0x00260016},
    {{Block::kDce, 2, 0x05b7, "HUBPREQ0_BLANK_OFFSET_1"}, 0x00001721},
    {{Block::kDce, 2, 0x05b8, "HUBPREQ0_DST_DIMENSIONS"}, 0x00021c9f},
    {{Block::kDce, 2, 0x05b9, "HUBPREQ0_DST_AFTER_SCALER"}, 0x00000019},
    {{Block::kDce, 2, 0x05cc, "HUBPREQ0_REF_FREQ_TO_PIX_FREQ"}, 0x0001970e},
    {{Block::kDce, 2, 0x05bd, "HUBPREQ0_VBLANK_PARAMETERS_1"}, 0x00000195},
    {{Block::kDce, 2, 0x05c1, "HUBPREQ0_NOM_PARAMETERS_0"}, 0x00000200},
    {{Block::kDce, 2, 0x05c2, "HUBPREQ0_NOM_PARAMETERS_1"}, 0x00010e4f},
    {{Block::kDce, 2, 0x05c5, "HUBPREQ0_NOM_PARAMETERS_4"}, 0x00000020},
    {{Block::kDce, 2, 0x05c6, "HUBPREQ0_NOM_PARAMETERS_5"}, 0x000010e4},
    {{Block::kDce, 2, 0x05ca, "HUBPREQ0_PER_LINE_DELIVERY"}, 0x000001fc},
    {{Block::kDce, 2, 0x05be, "HUBPREQ0_VBLANK_PARAMETERS_2"}, 0x00000000},
    {{Block::kDce, 2, 0x05c3, "HUBPREQ0_NOM_PARAMETERS_2"}, 0x00000000},
    {{Block::kDce, 2, 0x05c4, "HUBPREQ0_NOM_PARAMETERS_3"}, 0x00000000},
    {{Block::kDce, 2, 0x05c7, "HUBPREQ0_NOM_PARAMETERS_6"}, 0x00000020},
    {{Block::kDce, 2, 0x05c8, "HUBPREQ0_NOM_PARAMETERS_7"}, 0x00000000},
    {{Block::kDce, 2, 0x059c, "HUBPREQ0_DCN_TTU_QOS_WM"}, 0x08720000},
    {{Block::kDce, 2, 0x059e, "HUBPREQ0_DCN_SURF0_TTU_CNTL0"}, 0x080031a4},
    {{Block::kDce, 2, 0x05a0, "HUBPREQ0_DCN_SURF1_TTU_CNTL0"}, 0x08000000},
    {{Block::kDce, 2, 0x05a2, "HUBPREQ0_DCN_CUR0_TTU_CNTL0"}, 0x080032e1},
    {{Block::kDce, 2, 0x0569, "HUBP0_HUBPREQ_DEBUG_DB"}, 0x00000100},
    {{Block::kDce, 2, 0x05ba, "HUBPREQ0_PREFETCH_SETTINS"}, 0x2a080000},
    {{Block::kDce, 2, 0x05bb, "HUBPREQ0_PREFETCH_SETTINS_C"}, 0x00080000},
    {{Block::kDce, 2, 0x05bc, "HUBPREQ0_VBLANK_PARAMETERS_0"}, 0x00000301},
    {{Block::kDce, 2, 0x05bf, "HUBPREQ0_VBLANK_PARAMETERS_3"}, 0x00000195},
    {{Block::kDce, 2, 0x05c0, "HUBPREQ0_VBLANK_PARAMETERS_4"}, 0x00000195},
    {{Block::kDce, 2, 0x05c9, "HUBPREQ0_PER_LINE_DELIVERY_PRE"}, 0x000001fc},
    {{Block::kDce, 2, 0x059f, "HUBPREQ0_DCN_SURF0_TTU_CNTL1"}, 0x000031a4},
    {{Block::kDce, 2, 0x05a1, "HUBPREQ0_DCN_SURF1_TTU_CNTL1"}, 0x00000000},
    {{Block::kDce, 2, 0x05a3, "HUBPREQ0_DCN_CUR0_TTU_CNTL1"}, 0x000032e1},
    {{Block::kDce, 2, 0x059d, "HUBPREQ0_DCN_GLOBAL_TTU_CNTL"}, 0xe00004c3},
};

// The panel's pixel clock the recording was made beside, and the monitor's timing.
constexpr uint32_t kRecordedPanelClockKhz = 138'650;
constexpr uint32_t kRecordedClockKhz = 241'500;
constexpr uint32_t kRecordedWidth = 2560;
constexpr uint32_t kRecordedHeight = 1440;
constexpr uint32_t kRecordedHorizontalTotal = 2720;
constexpr uint32_t kRecordedVerticalTotal = 1481;

// hubbub1_program_watermarks' arbitration settings: saturation at 60 us of the 48 MHz reference
// clock, and 68 requests outstanding to the data fabric at least.
constexpr uint32_t kArbSatLevel = 0x00000b40;
constexpr uint32_t kArbMinRequestsOutstanding = 0x00440000;
constexpr uint32_t kArbMinRequestsOutstandingMask = 0x01ff0000;

// What amdgpu's commits gave the pipe besides the schedule: the output pipe's bit depth reduction
// (none, with spatial dithering's random parts set up as opp1_program_fmt leaves them) and its
// clamp and dynamic expansion for 8-bit RGB, the line buffer's format and partitions for an
// unscaled picture, and the color blocks' bypasses and identity output matrix.
constexpr uint32_t kFmtBitDepth = 0x0000c900;
constexpr uint32_t kFmtBitDepthMask = 0x0000ffff;
constexpr uint32_t kFmtClamp = 0x00000001;
constexpr uint32_t kFmtDynamicExpansion = 0x00000011;
constexpr uint32_t kLbDataFormat = 0x00001003;
constexpr uint32_t kLbMemoryCtrl = 0x00003f01;
constexpr uint32_t kMpccBlend = 0xffff0022;
constexpr uint32_t kBnsIdentity = 0x20000000;
constexpr uint32_t kOcscIdentity[] = {0x00002000, 0, 0x20000000, 0, 0, 0x00002000};
constexpr uint32_t kOcscMode = 0x00000004;
constexpr uint32_t kHdrMultIdentity = 0x0001f000;
constexpr uint32_t kCmoutRounding = 0x00000008;
constexpr uint32_t kCmoutRoundingMask = 0x0000000f;
constexpr uint32_t kCmControl = 0x00000100;
// A linear surface, as amdgpu and firmware describe one: no swizzle, two-dimensional.
constexpr uint32_t kTilingLinear = 0x00000080;
// The line amdgpu sends the audio InfoFrame and the AVI InfoFrame's generic packet on.
constexpr uint32_t kInfoFrameLine = 2;

// The PHY's lanes for TMDS, and how long amdgpu's display core waits for what it waits on.
constexpr uint8_t kTmdsLanes = 4;
constexpr auto kClockOnTimeout = std::chrono::microseconds(1000);
constexpr auto kPowerDomainTimeout = std::chrono::microseconds(1000);
constexpr auto kBlankTimeout = std::chrono::milliseconds(100);
constexpr auto kOtgStopTimeout = std::chrono::milliseconds(100);
constexpr auto kAfmtConflictTimeout = std::chrono::microseconds(500);
// What hdmi_avmute waits for the sink to see AVMUTE before the link goes: two frames at 60 Hz.
constexpr auto kAvmuteSettle = std::chrono::milliseconds(34);
// How long report waits before reading whether frames go out.
constexpr auto kSettle = std::chrono::milliseconds(100);

// Rows of a linear surface start on 64 pixels, so the pitch register's rounding never matters (The
// display engine in the README), and surfaces on 64 KB.
constexpr uint32_t kPitchAlignment = 64;
constexpr size_t kSurfaceAlignment = 64 * 1024;

// The pipe connectors are lit on.
constexpr unsigned kLightingPipe = 1;

// The timing generator's disable point: at the end of the first line of the vertical blank.
constexpr uint32_t kDisablePointVblank = 3;
// PGFSM_PWR_STATUS reads zero when the domain is on, and its gated state when off.
constexpr uint32_t kDomainOn = 0;
constexpr uint32_t kDomainGated = 2;
} // namespace

std::optional<Schedule> recordedSchedule(const display::Timing &timing,
                                         uint32_t panelPixelClockKhz) {
  if ((panelPixelClockKhz != kRecordedPanelClockKhz) ||
      (timing.pixelClockKhz != kRecordedClockKhz) || (timing.width != kRecordedWidth) ||
      (timing.height != kRecordedHeight) || (timing.horizontalTotal != kRecordedHorizontalTotal) ||
      (timing.verticalTotal != kRecordedVerticalTotal) || timing.interlaced) {
    return std::nullopt;
  }
  Schedule schedule;
  schedule.hub.assign(std::begin(kMonitorHub), std::end(kMonitorHub));
  schedule.vstartup = 0x0000000d;
  schedule.vupdate = 0x00fe02a8;
  schedule.vready = 0x00000154;
  schedule.verticalInterrupt2 = 0x0000001a;
  // urgent 6.937 us, PTE and meta urgent 14.937, self refresh enter 21.937 and exit 20.541, DRAM
  // clock change 23.937, at 48 MHz: the DTN log's values once the monitor's plane was lit.
  schedule.watermarks[0] = 0x14d;
  schedule.watermarks[1] = 0x2cd;
  schedule.watermarks[2] = 0x41d;
  schedule.watermarks[3] = 0x3da;
  schedule.watermarks[4] = 0x47d;
  // The display and DPP clocks were 245.134 MHz, for which amdgpu asked the SMU for 246, and the
  // display controller's deep sleep floor 16.603 MHz, which it asked for as 17.
  schedule.displayClockMhz = displayClockFor(timing.pixelClockKhz);
  schedule.deepSleepMhz = 17;
  return schedule;
}

Pipe::Pipe(base::Executor &executor, const Mmio &mmio, VideoBios &bios, unsigned instance,
           uint32_t aloneDisplayClockMhz)
    : executor_(executor), mmio_(mmio), bios_(bios), instance_(instance),
      aloneDisplayClockMhz_(aloneDisplayClockMhz) {}

base::Async<bool> Pipe::sleep(std::chrono::microseconds time) {
  if (time.count() > 0) {
    auto timer = base::Timer::create();
    timer.setAfter(std::chrono::microseconds(static_cast<uint64_t>(time.count())));
    (void)co_await base::Awaitable(executor_, timer.handle());
  }
  co_return true;
}

base::Async<bool> Pipe::until(std::function<bool()> reached, std::chrono::microseconds limit,
                              std::chrono::microseconds period) {
  auto deadline = std::chrono::steady_clock::now() + limit;
  while (!reached()) {
    if (std::chrono::steady_clock::now() >= deadline) {
      co_return false;
    }
    co_await sleep(period);
  }
  co_return true;
}

bool Pipe::atom(unsigned table, std::span<uint32_t> parameters, const char *what) {
  return bios_.run(mmio_, table, parameters, what);
}

// transmitter_control_v1_6 as dcn10_link_encoder_enable_tmds_output and _disable_output fill it:
// four lanes carrying HDMI at the pixel clock, no front end named (the driver connects it).
bool Pipe::transmitter(uint8_t action, const char *what) {
  uint32_t parameters[8] = {
      uint32_t{static_cast<uint8_t>(path_.transmitter)} | (uint32_t{action} << 8) |
          (uint32_t{atom::kModeHdmi} << 16) | (uint32_t{kTmdsLanes} << 24),
      timing_.pixelClockKhz / 10,
      uint32_t{static_cast<uint8_t>(path_.hpd + 1)} |
          (uint32_t{static_cast<uint8_t>(path_.connector)} << 16),
  };
  return atom(atom::kTransmitterControl, parameters, what);
}

// set_pixel_clock_v7: the UNIPHY's own PLL from the crystal, as dce112_program_pix_clk asks for an
// HDMI stream at 8 bits a color, or, with no clock, powered down as
// dce110_clock_source_power_down asks.
bool Pipe::pixelClock(uint32_t kilohertz, const char *what) {
  auto pll = static_cast<uint8_t>(atom::kPllComboPhy0 + path_.transmitter);
  uint32_t parameters[4] = {};
  if (kilohertz) {
    parameters[0] = kilohertz * 10;
    parameters[1] = uint32_t{pll} | (uint32_t{static_cast<uint8_t>(path_.encoder)} << 8) |
                    (uint32_t{atom::kModeHdmi} << 16);
    parameters[2] = instance_;
  } else {
    parameters[1] = uint32_t{pll} | (uint32_t{atom::kPixelClockForcePll} << 24);
    parameters[2] = atom::kNoTimingGenerator;
  }
  return atom(atom::kSetPixelClock, parameters, what);
}

// rv1_update_clocks: how many displays are lit, the floors amdgpu gave the panel (which the two
// displays together did not raise), and the display clock through the second mailbox.
void Pipe::setClocks(uint32_t displays, uint32_t displayClockMhz, uint32_t deepSleepMhz) {
  Smu smu(mmio_);
  auto report = [](const char *what, const Smu::Answer &answer) {
    if (!answer.ok()) {
      base::logWarning("The SMU answered %s with %s (%x).", what, Smu::describe(answer.response),
                       answer.response);
    }
  };
  report("SetDisplayCount", smu.send(smu10::kSetDisplayCount, displays));
  report("SetHardMinFclkByFreq", smu.send(smu10::kSetHardMinFclkByFreq, Panel::kMinFabricClock));
  report("SetHardMinDcefclkByFreq",
         smu.send(smu10::kSetHardMinDcefclkByFreq, Panel::kMinDcefClock));
  report("SetMinDeepSleepDcefclk", smu.send(smu10::kSetMinDeepSleepDcefclk, deepSleepMhz));
  auto display = smu.sendDisplay(smu10::kSetDispclkFreq, displayClockMhz);
  report("SetDispclkFreq", display);
  base::logInfo("Display clock %u MHz for %u display(s) (asked %u); DENTIST_DISPCLK_CNTL %08x.",
                display.value, displays, displayClockMhz, mmio_.read(kDentistDispclkCntl));
}

// hubbub1_program_watermarks, every set the same, then the change taken at once
// (hubbub1_wm_change_req_wa). `values` holds a set's five, then the saturation level and the
// outstanding requests register whole.
void Pipe::writeWatermarks(std::span<const uint32_t> values) {
  for (unsigned set = 0; set < kWatermarkSets; ++set) {
    for (unsigned index = 0; index < kWatermarksPerSet; ++index) {
      mmio_.write(at(kDchubbubWatermarkA, set * kWatermarksPerSet + index, 1), values[index]);
    }
  }
  mmio_.write(kDchubbubArbSatLevel, values[kWatermarksPerSet]);
  mmio_.write(kDchubbubArbDfReqOutstand, values[kWatermarksPerSet + 1]);
  mmio_.modify(kDchubbubWatermarkChangeCntl, kWatermarkChangeRequest, 0);
  mmio_.modify(kDchubbubWatermarkChangeCntl, 0, kWatermarkChangeRequest);
}

// dcn10_dpp_pg_control and dcn10_hubp_pg_control: the pipe's DPP (domain 2n+1), then its DCHUBP
// (domain 2n), on or gated.
base::Async<bool> Pipe::powerDomains(bool on) {
  mmio_.write(kDcIpRequestCntl, kIpRequestEnable);
  for (auto domain : {2 * instance_ + 1, 2 * instance_}) {
    mmio_.modify(at(kDomain0PgConfig, domain, kDomainStride),
                 kDomainPowerGate | kDomainPowerForceOn, on ? 0 : kDomainPowerGate);
    auto status = at(kDomain0PgStatus, domain, kDomainStride);
    auto wanted = on ? kDomainOn : kDomainGated;
    if (!co_await until(
            [this, status, wanted] {
              return ((mmio_.read(status) & kDomainPgfsmPwrStatus) >> kDomainPgfsmPwrStatusShift) ==
                     wanted;
            },
            kPowerDomainTimeout, std::chrono::microseconds(10))) {
      base::logWarning("Display power domain %u did not go %s (%08x).", domain, on ? "on" : "off",
                       mmio_.read(status));
    }
  }
  mmio_.write(kDcIpRequestCntl, 0);
  co_return true;
}

// optc1_lock: the update lock follows this timing generator, and the pipe's double-buffered
// registers keep their values until unlock.
void Pipe::lock() {
  mmio_.write(place(kOtg0GlobalControl0, kOtgStride), instance_ << kOtgMasterUpdateLockSelectShift);
  mmio_.write(place(kOtg0MasterUpdateLock, kOtgStride), kOtgUpdateLock);
}

void Pipe::unlock() { mmio_.write(place(kOtg0MasterUpdateLock, kOtgStride), 0); }

// optc1_tg_init, as dcn10_init_hw runs it on every timing generator, then
// dcn10_enable_stream_timing: the output pipe's format, the timing generator's clocks, the pixel
// clock, the timing (optc1_program_timing), and the generator started sending black
// (optc1_enable_crtc).
base::Async<bool> Pipe::startTiming(const Schedule &schedule) {
  auto doubleBuffer = place(kOtg0DoubleBufferControl, kOtgStride);
  mmio_.modify(doubleBuffer, kOtgRangeTimingUpdateMode | kOtgBlankDataDoubleBuffer,
               kOtgRangeTimingUpdateAfterLock | kOtgBlankDataDoubleBuffer);
  mmio_.modify(place(kOdm0InputGlobalControl, kOdmStride), 0, kOptcUnderflowClear);

  mmio_.modify(place(kFmt0BitDepthControl, kOppStride), kFmtBitDepthMask, 0);
  for (const auto *seed : {&kFmt0DitherRandRSeed, &kFmt0DitherRandGSeed, &kFmt0DitherRandBSeed}) {
    mmio_.write(place(*seed, kOppStride), 0);
  }
  mmio_.modify(place(kFmt0BitDepthControl, kOppStride), kFmtBitDepthMask, kFmtBitDepth);
  mmio_.write(place(kFmt0ClampCntl, kOppStride), kFmtClamp);
  mmio_.write(place(kFmt0DynamicExpCntl, kOppStride), kFmtDynamicExpansion);

  auto inputClock = place(kOdm0InputClockControl, kOdmStride);
  auto otgClock = place(kOtg0ClockControl, kOtgStride);
  mmio_.modify(inputClock, 0, kOptcInputClockEnable | kOptcInputClockGateDisable);
  mmio_.modify(otgClock, 0, kOtgClockEnable | kOtgClockGateDisable);
  if (!co_await until(
          [this, inputClock, otgClock] {
            return (mmio_.read(inputClock) & kOptcInputClockOn) &&
                   (mmio_.read(otgClock) & kOtgClockOn);
          },
          kClockOnTimeout, std::chrono::microseconds(10))) {
    base::logWarning("Timing generator %u's clocks did not come on (%08x %08x).", instance_,
                     mmio_.read(inputClock), mmio_.read(otgClock));
  }
  if (!pixelClock(timing_.pixelClockKhz, "the monitor's pixel clock")) {
    co_return false;
  }

  auto registers = timingRegisters(timing_);
  mmio_.write(place(kOtg0HTotal, kOtgStride), registers.horizontalTotal);
  mmio_.write(place(kOtg0HSyncA, kOtgStride), registers.horizontalSync);
  mmio_.write(place(kOtg0HBlankStartEnd, kOtgStride), registers.horizontalBlank);
  mmio_.write(place(kOtg0HSyncACntl, kOtgStride), registers.horizontalSyncNegative);
  mmio_.write(place(kOtg0VTotal, kOtgStride), registers.verticalTotal);
  mmio_.write(place(kOtg0VTotalMax, kOtgStride), registers.verticalTotal);
  mmio_.write(place(kOtg0VTotalMin, kOtgStride), registers.verticalTotal);
  mmio_.write(place(kOtg0VSyncA, kOtgStride), registers.verticalSync);
  mmio_.write(place(kOtg0VBlankStartEnd, kOtgStride), registers.verticalBlank);
  mmio_.write(place(kOtg0VSyncACntl, kOtgStride), registers.verticalSyncNegative);
  mmio_.write(place(kOtg0InterlaceControl, kOtgStride), 0);
  auto vtg = place(kVtg0Control, kVtgStride);
  mmio_.modify(vtg, kVtg0Enable | kVtgVcountInit | kVtgFp2,
               registers.vcountInit << kVtgVcountInitShift);
  mmio_.write(place(kOtg0VstartupParam, kOtgStride), schedule.vstartup);
  mmio_.write(place(kOtg0VupdateParam, kOtgStride), schedule.vupdate);
  mmio_.write(place(kOtg0VreadyParam, kOtgStride), schedule.vready);
  mmio_.write(place(kOtg0HTimingCntl, kOtgStride), 0);
  mmio_.write(place(kOtg0BlackColor, kOtgStride), 0);

  // Black from the first frame: the blank taken at once rather than at a frame's start, since the
  // generator is not running yet.
  auto blank = place(kOtg0BlankControl, kOtgStride);
  mmio_.modify(blank, kOtgBlankDataEnable | kOtgBlankDeMode, kOtgBlankDataEnable);
  mmio_.modify(doubleBuffer, kOtgBlankDataDoubleBuffer, 0);
  if (!co_await until([this, blank] { return mmio_.read(blank) & kOtgCurrentBlankState; },
                      kBlankTimeout, std::chrono::microseconds(100))) {
    base::logWarning("Timing generator %u did not blank (%08x).", instance_, mmio_.read(blank));
  }
  mmio_.modify(doubleBuffer, 0, kOtgBlankDataDoubleBuffer);

  mmio_.write(place(kOdm0DataSourceSelect, kOdmStride), instance_ << kOdmSourceShift);
  mmio_.modify(vtg, 0, kVtg0Enable);
  mmio_.modify(place(kOtg0Control, kOtgStride), kOtgDisablePointCntl | kOtgMasterEnable,
               (kDisablePointVblank << kOtgDisablePointCntlShift) | kOtgMasterEnable);
  mmio_.write(place(kOtg0VerticalInterrupt2Position, kOtgStride), schedule.verticalInterrupt2);
  mmio_.write(place(kOtg0GlobalControl2, kOtgStride), instance_ << kOtgManualFlowSelectShift);
  mmio_.write(place(kOtg0TrigaCntl, kOtgStride),
              kOtgTrigaManual | (instance_ << kOtgTrigaPipeShift));
  mmio_.write(place(kOtg0StaticScreenControl, kOtgStride), kOtgStaticScreenFrames);
  co_return true;
}

// core_link_enable_stream for HDMI: the stream encoder on the timing generator, the DIG in HDMI
// mode, the video BIOS's encoder setup, HDMI's packets and the AVI InfoFrame
// (enc1_stream_encoder_hdmi_set_stream_attribute and enc1_update_hdmi_info_packets), then the link
// (enable_link_hdmi). The transmitter's enable table disconnects the DIG from its front end, so
// dce110_enable_stream connects it again after.
bool Pipe::startStream() {
  auto frontEnd = dig(kDigFeCntl);
  auto backEnd = link(kDigBeCntl);
  mmio_.modify(frontEnd, kDigSourceSelect, instance_);
  mmio_.modify(backEnd, kDigMode | kDigHpdSelect,
               (kDigModeHdmi << kDigModeShift) | (path_.hpd << kDigHpdSelectShift));
  mmio_.modify(frontEnd, kDigStereosyncSelect, instance_ << kDigStereosyncSelectShift);
  mmio_.modify(frontEnd, 0, kDigStereosyncGate);

  // dig_encoder_stream_setup_parameters_v1_5: no bits per color, as amdgpu leaves it for HDMI.
  uint32_t encoder[4] = {
      instance_ | (uint32_t{atom::kEncoderStreamSetup} << 8) | (uint32_t{atom::kModeHdmi} << 16) |
          (uint32_t{kTmdsLanes} << 24),
      timing_.pixelClockKhz / 10,
  };
  if (!atom(atom::kDigEncoderControl, encoder, "setting up the monitor's stream encoder")) {
    return false;
  }
  mmio_.modify(frontEnd, kDigTmdsEncoding, 0);

  mmio_.modify(dig(kHdmiControl),
               kHdmiKeepoutMode | kHdmiDataScramble | kHdmiClockChannelRate |
                   kHdmiNoExtraNullPacket | kHdmiPacketGenVersion | kHdmiDeepColor,
               kHdmiKeepoutMode | kHdmiNoExtraNullPacket | kHdmiPacketGenVersion);
  mmio_.modify(dig(kHdmiVbiPacketControl), kHdmiGcCont | kHdmiGcSend | kHdmiNullSend | kHdmiAcpSend,
               kHdmiGcCont | kHdmiGcSend | kHdmiNullSend);
  mmio_.modify(dig(kHdmiInfoframeControl0), 0, kHdmiAudioInfoSend);
  mmio_.modify(dig(kAfmtInfoframeControl0), 0, kAfmtAudioInfoUpdate);
  mmio_.modify(dig(kHdmiInfoframeControl1), kHdmiAudioInfoLine,
               kInfoFrameLine << kHdmiAudioInfoLineShift);
  mmio_.modify(dig(kHdmiGc), kHdmiGcAvmute, 0);

  // enc1_update_generic_info_packet into the first generic packet, sent on every frame.
  auto frame = aviInfoFrame(timing_);
  mmio_.modify(dig(kHdmiDbControl), 0, kHdmiDbDisable);
  mmio_.modify(dig(kAfmtCntl), 0, kAfmtAudioClockEnable);
  for (unsigned tries = 0; mmio_.read(dig(kAfmtVbiPacketControl)) & kAfmtGenericConflict; ++tries) {
    if (tries * 10 > static_cast<unsigned>(kAfmtConflictTimeout.count())) {
      base::logWarning("The stream encoder's packet memory stayed busy.");
      break;
    }
    usleep(10);
  }
  mmio_.modify(dig(kAfmtVbiPacketControl), 0, kAfmtGenericConflictClear);
  mmio_.modify(dig(kAfmtVbiPacketControl), kAfmtGenericIndex, 0);
  mmio_.write(dig(kAfmtGenericHdr), frame.header);
  for (unsigned index = 0; index < 8; ++index) {
    mmio_.write(at(dig(kAfmtGeneric0), index, 1), frame.payload[index]);
  }
  mmio_.modify(dig(kAfmtVbiPacketControl1), 0, kAfmtGeneric0ImmediateUpdate);
  mmio_.modify(dig(kHdmiGenericPacketControl0),
               kHdmiGeneric0Send | kHdmiGeneric0Cont | (0x3fu << kHdmiGeneric0LineShift),
               kHdmiGeneric0Send | kHdmiGeneric0Cont | (kInfoFrameLine << kHdmiGeneric0LineShift));

  auto connected = (1u << instance_) << kDigFeSourceSelectShift;
  mmio_.modify(backEnd, 0, connected);
  if (!transmitter(atom::kActionEnable, "starting the monitor's PHY")) {
    return false;
  }
  mmio_.modify(backEnd, kDigFeSourceSelect, connected);
  for (const auto *reg :
       {&kOtg0TestPatternControl, &kOtg0TestPatternColor, &kOtg0TestPatternParameters}) {
    mmio_.write(place(*reg, kOtgStride), 0);
  }
  return true;
}

// dcn10_program_pipe for a linear 32-bit surface shown whole and unscaled, under the timing
// generator's update lock: the pipe's power and clocks, the system aperture the first pipe uses,
// the schedule's requests and deadlines, the DPP's format and bypasses, the MPCC feeding the output
// pipe, the surface, and the picture unblanked.
base::Async<bool> Pipe::showPlane(const Schedule &schedule, uint64_t surface, uint32_t pitch) {
  lock();
  co_await powerDomains(true);
  mmio_.modify(place(kHubp0ClkCntl, kHubpStride), 0, kHubpClockEnable);
  mmio_.modify(place(kOppPipe0Control, kOppStride), 0, kOppPipeClockEnable);
  for (const auto &reg : kHubpAperture) {
    mmio_.write(place(reg, kHubpStride), mmio_.read(reg));
  }
  mmio_.modify(place(kDppTop0Control, kDppStride), kDppClockEnable | kDppClockRateHalf,
               kDppClockEnable);
  auto hubp = place(kHubp0Cntl, kHubpStride);
  mmio_.modify(hubp, kHubpVtgSelect | kHubpBlankEnable | kHubpTtuDisable,
               (instance_ << kHubpVtgSelectShift) | kHubpBlankEnable | kHubpTtuDisable);
  for (const auto &setting : schedule.hub) {
    mmio_.write(place(setting.reg, kHubpStride), setting.value);
  }

  mmio_.write(place(kCnvc0FormatControl, kDppStride), kCnvcExpansionMode);
  mmio_.modify(place(kCm0IgamControl, kDppStride), kIgamLutMode, 0);
  mmio_.write(place(kCnvc0SurfacePixelFormat, kDppStride), kSurfaceFormatArgb8888);
  mmio_.modify(place(kCnvc0FormatControl, kDppStride), 0, kCnvcAlphaEnable);
  mmio_.write(place(kCm0IcscControl, kDppStride), 0);
  for (unsigned channel = 0; channel < 3; ++channel) {
    mmio_.write(at(place(kCm0BnsValuesR, kDppStride), channel, 1), kBnsIdentity);
  }

  mmio_.write(place(kMpcc0BotSel, kMpccStride), kMpcNone);
  mmio_.write(place(kMpcc0Control, kMpccStride), kMpccBlend);
  mmio_.write(place(kMpcc0TopSel, kMpccStride), instance_);
  mmio_.write(place(kMpcc0OppId, kMpccStride), instance_);
  mmio_.write(place(kMpcc0UpdateLockSel, kMpccStride), instance_);
  mmio_.write(place(kMpcOut0Mux, kMpcOutStride), instance_);
  for (const auto *background : {&kMpcc0BgRCr, &kMpcc0BgGY, &kMpcc0BgBCb}) {
    mmio_.write(place(*background, kMpccStride), 0);
  }

  auto size = (timing_.height << 16) | timing_.width;
  mmio_.write(place(kDscl0Autocal, kDppStride), 0);
  mmio_.write(place(kDscl0Control, kDppStride), 0);
  mmio_.write(place(kDscl0RecoutStart, kDppStride), 0);
  mmio_.write(place(kDscl0RecoutSize, kDppStride), size);
  mmio_.write(place(kDscl0MpcSize, kDppStride), size);
  mmio_.write(place(kDscl0SclMode, kDppStride), 0);
  mmio_.write(place(kDscl0LbDataFormat, kDppStride), kLbDataFormat);
  mmio_.write(place(kDscl0LbMemoryCtrl, kDppStride), kLbMemoryCtrl);
  for (const auto *dimension : {&kHubp0PriViewportDimension, &kHubp0SecViewportDimension,
                                &kHubp0PriViewportDimensionC, &kHubp0SecViewportDimensionC}) {
    mmio_.write(place(*dimension, kHubpStride), size);
  }
  for (const auto *start : {&kHubp0PriViewportStart, &kHubp0SecViewportStart,
                            &kHubp0PriViewportStartC, &kHubp0SecViewportStartC}) {
    mmio_.write(place(*start, kHubpStride), 0);
  }

  mmio_.write(place(kCm0GamutRemapControl, kDppStride), 0);
  for (unsigned index = 0; index < 6; ++index) {
    mmio_.write(at(place(kCm0OcscC11C12, kDppStride), index, 1), kOcscIdentity[index]);
  }
  mmio_.write(place(kCm0OcscControl, kDppStride), kOcscMode);

  mmio_.write(place(kHubp0SurfaceControl, kHubpStride), 0);
  mmio_.write(place(kHubp0AddrConfig, kHubpStride), 0);
  mmio_.write(place(kHubp0TilingConfig, kHubpStride), kTilingLinear);
  mmio_.write(place(kHubp0SurfacePitch, kHubpStride), pitch - 1);
  mmio_.write(place(kHubp0SurfaceConfig, kHubpStride), kSurfaceFormatArgb8888);
  mmio_.write(place(kHubp0FlipControl, kHubpStride), 0);
  mmio_.write(place(kHubp0SurfaceAddressHigh, kHubpStride), static_cast<uint32_t>(surface >> 32));
  mmio_.write(place(kHubp0SurfaceAddress, kHubpStride), static_cast<uint32_t>(surface));
  mmio_.modify(hubp, kHubpBlankEnable | kHubpTtuDisable, 0);

  mmio_.write(place(kCm0HdrMultCoef, kDppStride), kHdrMultIdentity);
  mmio_.modify(place(kCm0CmoutControl, kDppStride), kCmoutRoundingMask, kCmoutRounding);
  mmio_.write(place(kCm0Control, kDppStride), kCmControl);
  mmio_.write(place(kCm0DgamControl, kDppStride), 0);
  mmio_.write(place(kCm0RgamControl, kDppStride), 0);

  mmio_.modify(place(kOtg0BlankControl, kOtgStride), kOtgBlankDataEnable, 0);
  mmio_.modify(place(kOdm0InputGlobalControl, kOdmStride), 0, kOptcUnderflowClear);
  unlock();

  // The watermarks the new pipe's fetch was set against, taken now that it is (as amdgpu's
  // commit asks again), and a frame started for it (optc1_program_manual_trigger).
  mmio_.modify(kDchubbubWatermarkChangeCntl, kWatermarkChangeRequest, 0);
  mmio_.modify(kDchubbubWatermarkChangeCntl, 0, kWatermarkChangeRequest);
  mmio_.write(place(kOtg0ManualFlowControl, kOtgStride), kOtgManualFlow);
  mmio_.write(place(kOtg0ManualFlowControl, kOtgStride), 0);
  co_return true;
}

// Whether the pipe is putting frames out, read a few frames after it was lit: its frame count, the
// timing generator's position, and the hub's and output's underflow flags, which are then cleared.
// Always true.
base::Async<bool> Pipe::report() {
  auto frameCount = place(kOtg0FrameCount, kOtgStride);
  auto before = mmio_.read(frameCount) & kOtgFrameCountMask;
  co_await sleep(std::chrono::duration_cast<std::chrono::microseconds>(kSettle));
  auto after = mmio_.read(frameCount) & kOtgFrameCountMask;
  auto hubp = place(kHubp0Cntl, kHubpStride);
  auto hubpState = mmio_.read(hubp);
  auto optc = mmio_.read(place(kOdm0InputGlobalControl, kOdmStride));
  base::logInfo(
      "Pipe %u: %u frames in %lld ms; OTG %08x at %08x, blank %08x; HUBP %08x; OPTC %08x; "
      "DIG %08x %08x (enable %08x); clock %08x.",
      instance_, (after - before) & kOtgFrameCountMask, static_cast<long long>(kSettle.count()),
      mmio_.read(place(kOtg0Control, kOtgStride)),
      mmio_.read(place(kOtg0StatusPosition, kOtgStride)),
      mmio_.read(place(kOtg0BlankControl, kOtgStride)), hubpState, optc,
      mmio_.read(dig(kDigFeCntl)), mmio_.read(link(kDigBeCntl)), mmio_.read(link(kDigBeEnCntl)),
      mmio_.read(kDentistDispclkCntl));
  if ((hubpState & kHubpUnderflowStatus) || (optc & kOptcUnderflowOccurred)) {
    base::logWarning("Pipe %u underflowed after it was lit.", instance_);
    mmio_.modify(hubp, 0, kHubpUnderflowClear);
    mmio_.modify(place(kOdm0InputGlobalControl, kOdmStride), 0, kOptcUnderflowClear);
  }
  co_return true;
}

base::Async<bool> Pipe::light(const DisplayPath &path, const display::Timing &timing,
                              const Schedule &schedule, uint64_t surface, uint32_t pitch) {
  path_ = path;
  timing_ = timing;
  if (aloneWatermarks_.empty()) {
    for (unsigned index = 0; index < kWatermarksPerSet; ++index) {
      aloneWatermarks_.push_back(mmio_.read(at(kDchubbubWatermarkA, index, 1)));
    }
    aloneWatermarks_.push_back(mmio_.read(kDchubbubArbSatLevel));
    aloneWatermarks_.push_back(mmio_.read(kDchubbubArbDfReqOutstand));
  }
  auto refresh = timing.refreshMillihertz();
  base::logInfo("Lighting pipe %u: %ux%u at %u.%03u Hz, %u kHz, over UNIPHY %c as HDMI.", instance_,
                timing.width, timing.height, refresh / 1000, refresh % 1000, timing.pixelClockKhz,
                static_cast<char>('A' + path.transmitter));

  mmio_.modify(kBiosScratch6, 0, kBiosCriticalState);
  setClocks(2, schedule.displayClockMhz, schedule.deepSleepMhz);
  std::vector<uint32_t> watermarks(std::begin(schedule.watermarks), std::end(schedule.watermarks));
  watermarks.push_back(kArbSatLevel);
  watermarks.push_back((aloneWatermarks_[kWatermarksPerSet + 1] & ~kArbMinRequestsOutstandingMask) |
                       kArbMinRequestsOutstanding);
  writeWatermarks(watermarks);

  lit_ = true;
  auto ok = co_await startTiming(schedule);
  ok = ok && startStream();
  ok = ok && co_await showPlane(schedule, surface, pitch);
  mmio_.modify(kBiosScratch6, kBiosCriticalState, 0);
  if (!ok) {
    base::logError("Pipe %u could not be lit; putting it out again.", instance_);
    co_await putOut();
    co_return false;
  }
  co_await report();
  co_return true;
}

base::Async<bool> Pipe::putOut() {
  if (!lit_) {
    co_return true;
  }
  base::logInfo("Putting pipe %u out.", instance_);
  mmio_.modify(kBiosScratch6, 0, kBiosCriticalState);

  // dcn10_plane_atomic_disconnect and _disable: black at the next frame, the MPCC out of the output
  // pipe, the fetch blanked, and once the frame has gone, the pipe's clocks off and power gated.
  auto blank = place(kOtg0BlankControl, kOtgStride);
  lock();
  mmio_.write(place(kOtg0BlackColor, kOtgStride), 0);
  mmio_.modify(blank, kOtgBlankDataEnable | kOtgBlankDeMode, kOtgBlankDataEnable);
  mmio_.write(place(kMpcOut0Mux, kMpcOutStride), kMpcNone);
  for (const auto *reg : {&kMpcc0TopSel, &kMpcc0BotSel, &kMpcc0OppId, &kMpcc0UpdateLockSel}) {
    mmio_.write(place(*reg, kMpccStride), kMpcNone);
  }
  mmio_.modify(place(kHubp0Cntl, kHubpStride), 0, kHubpBlankEnable | kHubpTtuDisable);
  unlock();
  if (!co_await until([this, blank] { return mmio_.read(blank) & kOtgCurrentBlankState; },
                      kBlankTimeout, std::chrono::microseconds(1000))) {
    base::logWarning("Timing generator %u did not blank (%08x).", instance_, mmio_.read(blank));
  }
  mmio_.modify(place(kHubp0ClkCntl, kHubpStride), kHubpClockEnable, 0);
  mmio_.modify(place(kDppTop0Control, kDppStride), kDppClockEnable, 0);
  co_await powerDomains(false);

  // core_link_disable_stream for HDMI: AVMUTE sent until the sink has seen it, the packets
  // stopped, the DIG let go of its front end, then the PHY off (disable_link_output).
  mmio_.modify(dig(kHdmiGc), 0, kHdmiGcAvmute);
  co_await sleep(std::chrono::duration_cast<std::chrono::microseconds>(kAvmuteSettle));
  for (const auto &reg : kHdmiGenericPacketControl) {
    mmio_.write(dig(reg), 0);
  }
  mmio_.modify(link(kDigBeCntl), (1u << instance_) << kDigFeSourceSelectShift, 0);
  transmitter(atom::kActionDisable, "stopping the monitor's PHY");

  // optc1_disable_crtc, then the generator's clocks and the PHY's PLL off.
  mmio_.modify(place(kOtg0Control, kOtgStride), kOtgDisablePointCntl | kOtgMasterEnable,
               kDisablePointVblank << kOtgDisablePointCntlShift);
  mmio_.modify(place(kVtg0Control, kVtgStride), kVtg0Enable, 0);
  auto otgClock = place(kOtg0ClockControl, kOtgStride);
  if (!co_await until([this, otgClock] { return !(mmio_.read(otgClock) & kOtgBusy); },
                      kOtgStopTimeout, std::chrono::microseconds(1000))) {
    base::logWarning("Timing generator %u did not stop.", instance_);
  }
  mmio_.modify(otgClock, kOtgClockEnable | kOtgClockGateDisable, 0);
  mmio_.modify(place(kOdm0InputClockControl, kOdmStride),
               kOptcInputClockEnable | kOptcInputClockGateDisable, 0);
  pixelClock(0, "powering the monitor's PLL down");

  setClocks(1, aloneDisplayClockMhz_, Panel::kMinDeepSleepDcefClock);
  writeWatermarks(aloneWatermarks_);
  mmio_.modify(kBiosScratch6, kBiosCriticalState, 0);
  lit_ = false;
  co_return true;
}

// optc1_set_blank: black from the start of the next frame, or the picture again.
base::Async<bool> Pipe::blank(bool blanked) {
  if (!lit_) {
    co_return true;
  }
  auto blank = place(kOtg0BlankControl, kOtgStride);
  mmio_.modify(blank, kOtgBlankDataEnable | kOtgBlankDeMode, blanked ? kOtgBlankDataEnable : 0);
  if (!co_await until(
          [this, blank, blanked] {
            return ((mmio_.read(blank) & kOtgCurrentBlankState) != 0) == blanked;
          },
          kBlankTimeout, std::chrono::microseconds(1000))) {
    base::logWarning("Timing generator %u did not %s (%08x).", instance_,
                     blanked ? "blank" : "unblank", mmio_.read(blank));
  }
  co_return true;
}
PipeLighting::PipeLighting(base::Executor &executor, const Mmio &mmio, VideoBios &bios,
                           CarveOutHeap &heap, uint32_t panelPixelClockKhz,
                           uint32_t panelDisplayClockMhz)
    : pipe_(executor, mmio, bios, kLightingPipe, panelDisplayClockMhz), heap_(heap),
      panelPixelClockKhz_(panelPixelClockKhz) {}

base::Async<SystemCallError> PipeLighting::light(const Connector &connector,
                                                 const display::Timing &timing, Surface &surface) {
  if (pipe_.lit() && (owner_ != connector.identifier)) {
    co_return SystemCallError::kOutOfBounds;
  }
  auto tmds = (connector.path.type() == DisplayPath::kHdmi) || connector.adaptor.has_value();
  auto schedule = recordedSchedule(timing, panelPixelClockKhz_);
  if (!tmds || !schedule) {
    auto refresh = timing.refreshMillihertz();
    base::logInfo("%s: nothing recorded to light %ux%u at %u.%03u Hz (%u kHz) %s with; only "
                  "the laptop's recorded HDMI mode lights so far.",
                  connector.name.c_str(), timing.width, timing.height, refresh / 1000,
                  refresh % 1000, timing.pixelClockKhz,
                  tmds ? "beside the panel" : "over DisplayPort");
    co_return SystemCallError::kNoCall;
  }
  co_await putOut(connector);

  auto pitch = (timing.width + kPitchAlignment - 1) & ~(kPitchAlignment - 1);
  auto bytes = size_t{pitch} * timing.height * 4;
  surface_ = heap_.allocate(bytes, kSurfaceAlignment);
  if (!surface_) {
    base::logWarning("%s: no frame buffer memory for a %ux%u surface.", connector.name.c_str(),
                     timing.width, timing.height);
    co_return SystemCallError::kNoMemory;
  }
  auto *words = reinterpret_cast<volatile uint64_t *>(surface_->cpu);
  for (size_t index = 0; index < bytes / 8; ++index) {
    words[index] = 0;
  }
  publish();

  owner_ = connector.identifier;
  if (!co_await pipe_.light(connector.path, timing, *schedule, surface_->gpu, pitch)) {
    heap_.free(*surface_);
    surface_.reset();
    co_return SystemCallError::kUnexpected;
  }
  surface.cpu = surface_->cpu;
  surface.pitch = pitch;
  co_return SystemCallError::kSuccess;
}

base::Async<bool> PipeLighting::putOut(const Connector &connector) {
  if (owner_ != connector.identifier) {
    co_return true;
  }
  co_await pipe_.putOut();
  if (surface_) {
    heap_.free(*surface_);
    surface_.reset();
  }
  owner_ = 0;
  co_return true;
}

base::Async<bool> PipeLighting::blank(const Connector &connector, bool blanked) {
  if (owner_ == connector.identifier) {
    co_await pipe_.blank(blanked);
  }
  co_return true;
}
} // namespace desktop::amdgpu
