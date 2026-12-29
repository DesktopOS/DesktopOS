/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU display pipes past the first
 *   Desktop Drivers
 **********************************************************/
#include "pipe.h"

#include "ddc.h"
#include "modeset.h"
#include "panel.h"
#include "smu.h"

#include <base/log.h>
#include <base/timer.h>
#include <unistd.h>

namespace desktop::amdgpu {
namespace {

// hubbub1_program_watermarks' arbitration settings: saturation at 60 us of the 48 MHz reference
// clock, and 68 requests outstanding to the data fabric at least.
constexpr uint32_t kArbSatLevel = 0x00000b40;
constexpr uint32_t kArbMinRequestsOutstanding = 0x00440000;
constexpr uint32_t kArbMinRequestsOutstandingMask = 0x01ff0000;

// What amdgpu's commits gave the pipe besides the schedule: the output pipe's bit depth reduction
// (spatial dithering to 8 bits a component with high-pass and RGB randomness, as
// resource_build_bit_depth_reduction_params gives an 8-bit stream by default, or to 10 as it gives
// a 10-bit one, its RGB randomness off for YCbCr), its pixel encoding (opp1_set_pixel_encoding:
// YCbCr 4:2:2 with subsampling mode 2), and its clamp and dynamic expansion for its bits a
// component, which opp1_set_dyn_expansion gives HDMI and DisplayPort but not eDP, the line buffer's
// format and partitions for an unscaled picture, and the color blocks' bypasses and the output
// matrix: the identity for RGB, and for YCbCr 4:2:2 amdgpu's BT.709 limited-range one
// (output_csc_matrix's COLOR_SPACE_YCBCR709_TYPE), as the 2026-11-18 USB-C capture has them, or in
// HDR its BT.2020 one (COLOR_SPACE_YCBCR2020_TYPE).
constexpr uint32_t kFmtBitDepth = 0x0000c900;
constexpr uint32_t kFmtBitDepthYcbcr = 0x00008900;
constexpr uint32_t kFmtBitDepth10 = 0x0000d100;
constexpr uint32_t kFmtBitDepth10Ycbcr = 0x00009100;
constexpr uint32_t kFmtBitDepthMask = 0x0000ffff;
constexpr uint32_t kFmtPixelEncodingMask = 0x003f0000;
constexpr uint32_t kFmtYcbcr422 = 0x00090000;
constexpr uint32_t kFmtClamp = 0x00000001;
constexpr uint32_t kFmtDynamicExpansion = 0x00000011;
constexpr uint32_t kFmtDynamicExpansion10 = 0x00000001;
constexpr uint32_t kFmtNoDynamicExpansion = 0;
constexpr uint32_t kLbDataFormat = 0x00001003;
constexpr uint32_t kLbMemoryCtrl = 0x00003f01;
constexpr uint32_t kMpccBlend = 0xffff0022;
constexpr uint32_t kBnsIdentity = 0x20000000;
constexpr uint32_t kOcscIdentity[] = {0x00002000, 0, 0x20000000, 0, 0, 0x00002000};
constexpr uint32_t kOcscYcbcr709[] = {0xf3450e04, 0x1004feb7, 0x139905d3,
                                      0x020101fa, 0xf533fcca, 0x10040e04};
constexpr uint32_t kOcscYcbcr2020[] = {0xf31d0e04, 0x1004fedf, 0x12940733,
                                       0x020101a0, 0xf5e6fc16, 0x10040e04};
constexpr uint32_t kOcscMode = 0x00000004;
constexpr uint32_t kHdrMultIdentity = 0x0001f000;
constexpr uint32_t kCmoutRounding = 0x00000008;
constexpr uint32_t kCmoutRoundingMask = 0x0000000f;
constexpr uint32_t kCmControl = 0x00000100;
// A linear surface, as amdgpu and firmware describe one: no swizzle, two-dimensional.
constexpr uint32_t kTilingLinear = 0x00000080;
// An HDMI sink's SCDC registers (HDMI 2.0): their I2C address on the DDC line, and the sink's
// version, the source's version and the TMDS configuration, whose two low bits scramble the stream
// and run the clock at a quarter of the character rate.
constexpr uint8_t kScdcAddress = 0x54;
constexpr uint8_t kScdcSinkVersion = 0x01;
constexpr uint8_t kScdcSourceVersion = 0x02;
constexpr uint8_t kScdcTmdsConfig = 0x20;
constexpr uint8_t kScdcScrambledQuarterClock = 0x03;

// The line amdgpu sends the audio InfoFrame and the other InfoFrames' generic packets on, and the
// generic packets it puts each in: over HDMI the AVI InfoFrame and the HDR one, and over
// DisplayPort the VSC packet and the HDR one.
constexpr uint32_t kInfoFrameLine = 2;
constexpr unsigned kAviPacket = 0;
constexpr unsigned kHdmiHdrPacket = 5;
constexpr unsigned kVscPacket = 0;
constexpr unsigned kDpHdrPacket = 3;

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

// dc_link_dp.c's attempts at training a DisplayPort link at one rate and lane count.
constexpr unsigned kTrainingAttempts = 4;

// The timing generator's disable point: at the end of the first line of the vertical blank.
constexpr uint32_t kDisablePointVblank = 3;
// PGFSM_PWR_STATUS reads zero when the domain is on, and its gated state when off.
constexpr uint32_t kDomainOn = 0;
constexpr uint32_t kDomainGated = 2;

// What a DisplayPort display's link is trained with, as decide_8b_10b_training_settings has it:
// enhanced framing and 0.5% downspread whatever the sink says, and its capabilities.
DisplayPortLink::Settings settingsFor(const Connector &connector, const dp::Link &link) {
  DisplayPortLink::Settings settings;
  settings.link = link;
  settings.enhancedFraming = true;
  settings.downspread = dp::dpcd::kSpreadAmp;
  settings.capabilities = connector.sink->capabilities;
  return settings;
}
} // namespace

Pipe::Pipe(base::Executor &executor, const Mmio &mmio, VideoBios &bios, unsigned instance,
           uint32_t aloneDisplayClockMhz, uint32_t dpReferenceHz)
    : executor_(executor), mmio_(mmio), bios_(bios), instance_(instance),
      aloneDisplayClockMhz_(aloneDisplayClockMhz), dpReferenceHz_(dpReferenceHz),
      frontEnd_(instance) {}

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
// four lanes carrying HDMI at the character rate, no front end named (the driver connects it).
bool Pipe::transmitter(uint8_t action, const char *what) {
  uint32_t parameters[8] = {
      uint32_t{static_cast<uint8_t>(path_.transmitter)} | (uint32_t{action} << 8) |
          (uint32_t{atom::kModeHdmi} << 16) | (uint32_t{kTmdsLanes} << 24),
      characterKhz() / 10,
      uint32_t{static_cast<uint8_t>(path_.hpd + 1)} |
          (uint32_t{static_cast<uint8_t>(path_.connector)} << 16),
  };
  return atom(atom::kTransmitterControl, parameters, what);
}

// set_pixel_clock_v7: the UNIPHY's own PLL from the crystal, as dce112_program_pix_clk asks for an
// HDMI stream, at its character rate, then dce112_program_pixel_clk_resync, which takes the pixel
// clock from that in deep color; or, with no clock, powered down as dce110_clock_source_power_down
// asks.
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
  if (!atom(atom::kSetPixelClock, parameters, what)) {
    return false;
  }
  if (path_.transmitter < std::size(kPhyPllPixclkResync)) {
    const auto &resync = kPhyPllPixclkResync[path_.transmitter];
    auto deep = kilohertz && (signal_.format.bits == 10) ? kPhyPllDeepColor30 : 0;
    if ((mmio_.read(resync) & kPhyPllDeepColor) != deep) {
      mmio_.modify(resync, kPhyPllDeepColor, deep);
    }
  }
  return true;
}

bool Pipe::dpPixelClock() {
  mmio_.write(at(kDpDto0Modulo, instance_, kDpDtoStride), dpReferenceHz_);
  uint32_t parameters[4] = {timing_.pixelClockKhz * 10,
                            uint32_t{atom::kPllDpDto} |
                                (uint32_t{static_cast<uint8_t>(path_.encoder)} << 8) |
                                (uint32_t{atom::kModeDp} << 16),
                            instance_};
  if (!atom(atom::kSetPixelClock, parameters, "the monitor's pixel clock")) {
    return false;
  }
  base::logInfo("Pipe %u's DP DTO: phase %08x over %08x, pixel rate control %08x.", instance_,
                mmio_.read(at(kDpDto0Phase, instance_, kDpDtoStride)),
                mmio_.read(at(kDpDto0Modulo, instance_, kDpDtoStride)),
                mmio_.read(at(kOtg0PixelRateCntl, instance_, kDpDtoStride)));
  return true;
}

// rv1_update_clocks: how many displays are lit, the data fabric's and display controller's
// floors and the deep sleep floor, and the display clock through the second mailbox.
void Pipe::setClocks(uint32_t displays, uint32_t fabricMhz, uint32_t displayControllerMhz,
                     uint32_t displayClockMhz, uint32_t deepSleepMhz) {
  Smu smu(mmio_);
  auto report = [](const char *what, const Smu::Answer &answer) {
    if (!answer.ok()) {
      base::logWarning("The SMU answered %s with %s (%x).", what, Smu::describe(answer.response),
                       answer.response);
    }
  };
  report("SetDisplayCount", smu.send(smu10::kSetDisplayCount, displays));
  report("SetHardMinFclkByFreq", smu.send(smu10::kSetHardMinFclkByFreq, fabricMhz));
  report("SetHardMinDcefclkByFreq",
         smu.send(smu10::kSetHardMinDcefclkByFreq, displayControllerMhz));
  report("SetMinDeepSleepDcefclk", smu.send(smu10::kSetMinDeepSleepDcefclk, deepSleepMhz));
  auto display = smu.sendDisplay(smu10::kSetDispclkFreq, displayClockMhz);
  report("SetDispclkFreq", display);
  base::logInfo("Display clock %u MHz for %u display(s) (asked %u), fabric at least %u MHz, "
                "display controller %u MHz, deep sleep %u MHz; DENTIST_DISPCLK_CNTL %08x.",
                display.value, displays, displayClockMhz, fabricMhz, displayControllerMhz,
                deepSleepMhz, mmio_.read(kDentistDispclkCntl));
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
// clock (the UNIPHY's PLL, or for DisplayPort, the DP DTO), the timing (optc1_program_timing), and
// the generator started sending black (optc1_enable_crtc).
base::Async<bool> Pipe::startTiming(const Schedule &schedule) {
  auto doubleBuffer = place(kOtg0DoubleBufferControl, kOtgStride);
  mmio_.modify(doubleBuffer, kOtgRangeTimingUpdateMode | kOtgBlankDataDoubleBuffer,
               kOtgRangeTimingUpdateAfterLock | kOtgBlankDataDoubleBuffer);
  mmio_.modify(place(kOdm0InputGlobalControl, kOdmStride), 0, kOptcUnderflowClear);

  auto ycbcr = signal_.format.encoding == Encoding::kYcbcr422;
  auto deep = signal_.format.bits == 10;
  mmio_.modify(place(kFmt0BitDepthControl, kOppStride), kFmtBitDepthMask, 0);
  mmio_.modify(place(kFmt0Control, kOppStride), kFmtPixelEncodingMask, ycbcr ? kFmtYcbcr422 : 0);
  for (const auto *seed : {&kFmt0DitherRandRSeed, &kFmt0DitherRandGSeed, &kFmt0DitherRandBSeed}) {
    mmio_.write(place(*seed, kOppStride), 0);
  }
  mmio_.modify(place(kFmt0BitDepthControl, kOppStride), kFmtBitDepthMask,
               deep ? (ycbcr ? kFmtBitDepth10Ycbcr : kFmtBitDepth10)
                    : (ycbcr ? kFmtBitDepthYcbcr : kFmtBitDepth));
  mmio_.write(place(kFmt0ClampCntl, kOppStride), kFmtClamp);
  mmio_.write(place(kFmt0DynamicExpCntl, kOppStride), panel_ ? kFmtNoDynamicExpansion
                                                      : deep ? kFmtDynamicExpansion10
                                                             : kFmtDynamicExpansion);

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
  auto clocked = panel_ ? panel_->setPixelClock()
                 : dp_  ? dpPixelClock()
                        : pixelClock(characterKhz(), "the monitor's pixel clock");
  if (!clocked) {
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

// write_scdc_data, before the PHY starts: a sink with SCDC version 1 told the source's version,
// then its TMDS configuration, scrambled with the clock at a quarter of the character rate past 340
// MHz and plain otherwise. A sink without SCDC answers nothing, which matters only past 340 MHz,
// where tmdsFormatFor needs it to have SCDC. False only if a scrambled stream's sink did not take
// its configuration.
bool Pipe::setUpSink() {
  DdcLine ddc(mmio_, path_.aux);
  uint8_t version = 0;
  if ((ddc.read(kScdcAddress, kScdcSinkVersion, std::span(&version, 1)) == DdcLine::Result::kOk) &&
      (version == 1)) {
    const uint8_t source = 1;
    (void)ddc.write(kScdcAddress, kScdcSourceVersion, std::span(&source, 1));
  }
  auto scrambled = characterKhz() > kTmdsUnscrambledKhz;
  const uint8_t config = scrambled ? kScdcScrambledQuarterClock : 0;
  auto result = ddc.write(kScdcAddress, kScdcTmdsConfig, std::span(&config, 1));
  if (scrambled && (result != DdcLine::Result::kOk)) {
    base::logWarning("Pipe %u: the sink did not take a scrambled stream's SCDC configuration: %s.",
                     instance_, DdcLine::describe(result));
    return false;
  }
  if (scrambled) {
    base::logInfo("Pipe %u: the sink expects a scrambled stream (SCDC version %u).", instance_,
                  version);
  }
  return true;
}

// core_link_enable_stream for HDMI: the stream encoder on the timing generator, the DIG in HDMI
// mode, the video BIOS's encoder setup, HDMI's packets, the AVI InfoFrame and in HDR its own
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
      frontEnd_ | (uint32_t{atom::kEncoderStreamSetup} << 8) | (uint32_t{atom::kModeHdmi} << 16) |
          (uint32_t{kTmdsLanes} << 24),
      characterKhz() / 10,
  };
  if (!atom(atom::kDigEncoderControl, encoder, "setting up the monitor's stream encoder")) {
    return false;
  }
  mmio_.modify(frontEnd, kDigTmdsEncoding, 0);

  // Past 340 MHz, HDMI 2.0's scrambling, with the clock channel at a quarter of the character rate.
  auto scrambled =
      characterKhz() > kTmdsUnscrambledKhz ? kHdmiDataScramble | kHdmiClockChannelRate : 0u;
  auto deep = signal_.format.bits == 10 ? kHdmiDeepColor30 : 0u;
  mmio_.modify(dig(kHdmiControl),
               kHdmiKeepoutMode | kHdmiDataScramble | kHdmiClockChannelRate |
                   kHdmiNoExtraNullPacket | kHdmiPacketGenVersion | kHdmiDeepColor,
               kHdmiKeepoutMode | kHdmiNoExtraNullPacket | kHdmiPacketGenVersion | scrambled |
                   deep);
  mmio_.modify(dig(kHdmiVbiPacketControl), kHdmiGcCont | kHdmiGcSend | kHdmiNullSend | kHdmiAcpSend,
               kHdmiGcCont | kHdmiGcSend | kHdmiNullSend);
  mmio_.modify(dig(kHdmiInfoframeControl0), 0, kHdmiAudioInfoSend);
  mmio_.modify(dig(kAfmtInfoframeControl0), 0, kAfmtAudioInfoUpdate);
  mmio_.modify(dig(kHdmiInfoframeControl1), kHdmiAudioInfoLine,
               kInfoFrameLine << kHdmiAudioInfoLineShift);
  mmio_.modify(dig(kHdmiGc), kHdmiGcAvmute, 0);

  // enc1_update_hdmi_info_packet, each sent on every frame.
  powerPackets();
  mmio_.modify(dig(kHdmiDbControl), 0, kHdmiDbDisable);
  writePacket(kAviPacket, aviInfoFrame(timing_, signal_));
  mmio_.modify(dig(kHdmiGenericPacketControl[kAviPacket / 2]),
               kHdmiGeneric0Send | kHdmiGeneric0Cont | (0x3fu << kHdmiGeneric0LineShift),
               kHdmiGeneric0Send | kHdmiGeneric0Cont | (kInfoFrameLine << kHdmiGeneric0LineShift));
  if (signal_.hdr) {
    writePacket(kHdmiHdrPacket, hdrInfoFrame(*signal_.hdr));
    mmio_.modify(dig(kHdmiGenericPacketControl[kHdmiHdrPacket / 2]),
                 kHdmiGeneric1Send | kHdmiGeneric1Cont | (0x3fu << kHdmiGeneric1LineShift),
                 kHdmiGeneric1Send | kHdmiGeneric1Cont |
                     (kInfoFrameLine << kHdmiGeneric1LineShift));
  }

  auto connected = (1u << frontEnd_) << kDigFeSourceSelectShift;
  if (!setUpSink()) {
    return false;
  }
  mmio_.modify(backEnd, 0, connected);
  if (!transmitter(atom::kActionEnable, "starting the monitor's PHY")) {
    return false;
  }
  mmio_.modify(backEnd, kDigFeSourceSelect, connected);
  for (const auto *reg :
       {&kOtg0TestPatternControl, &kOtg0TestPatternColor, &kOtg0TestPatternParameters}) {
    mmio_.write(place(*reg, kOtgStride), 0);
  }
  startAudio();
  return true;
}

// The DIG's packet memory, which InfoFrames, secondary data packets and the sound are sent from:
// amdgpu's dcn10_init_hw powers every DIG's ("power AFMT HDMI memory") where firmware forced them
// off.
void Pipe::powerPackets() {
  auto memoryShift = kHdmiMemPwrShift + kHdmiMemPwrStride * frontEnd_;
  if (!packetMemory_) {
    packetMemory_ = (mmio_.read(kDioMemPwrCtrl) >> memoryShift) & kHdmiMemPwr;
  }
  mmio_.modify(kDioMemPwrCtrl, kHdmiMemPwr << memoryShift, 0);
}

// enc1_update_generic_info_packet.
void Pipe::writePacket(unsigned index, const InfoPacket &packet) {
  mmio_.modify(dig(kAfmtCntl), 0, kAfmtAudioClockEnable);
  for (unsigned tries = 0; mmio_.read(dig(kAfmtVbiPacketControl)) & kAfmtGenericConflict; ++tries) {
    if (tries * 10 > static_cast<unsigned>(kAfmtConflictTimeout.count())) {
      base::logWarning("The stream encoder's packet memory stayed busy.");
      break;
    }
    usleep(10);
  }
  mmio_.modify(dig(kAfmtVbiPacketControl), 0, kAfmtGenericConflictClear);
  mmio_.modify(dig(kAfmtVbiPacketControl), kAfmtGenericIndex, index << kAfmtGenericIndexShift);
  mmio_.write(dig(kAfmtGenericHdr), packet.header);
  for (unsigned word = 0; word < std::size(packet.payload); ++word) {
    mmio_.write(at(dig(kAfmtGeneric0), word, 1), packet.payload[word]);
  }
  mmio_.modify(dig(kAfmtVbiPacketControl1), 0,
               index == kHdmiHdrPacket ? kAfmtGeneric5ImmediateUpdate
               : index == kDpHdrPacket ? kAfmtGeneric3ImmediateUpdate
                                       : kAfmtGeneric0ImmediateUpdate);
}

// enc1_stream_encoder_update_dp_info_packets, before the link is trained: how the pixels are
// encoded and what the picture was made for.
void Pipe::startDpPackets() {
  if (!signal_.hdr) {
    return;
  }
  powerPackets();
  const auto &format = signal_.format;
  writePacket(kVscPacket, infoPacket(dp::colorimetryPacket(format.bits, format.encoding ==
                                                                            Encoding::kYcbcr422)));
  writePacket(kDpHdrPacket, infoPacket(dp::hdrPacket(*signal_.hdr)));
  mmio_.modify(dig(kDpSecCntl), 0, kDpSecGeneric0Enable | kDpSecGeneric3Enable);
  mmio_.modify(dig(kDpSecCntl), 0, kDpSecStreamEnable);
}

base::Async<bool> Pipe::startDpStream() {
  auto &link = *dp_;
  if (!link.initialize()) {
    co_return false;
  }
  link.setStreamAttributes(frontEnd_, instance_, timing_, signal_);
  startDpPackets();
  if (!co_await link.train(*dpSettings_, kTrainingAttempts)) {
    co_return false;
  }
  link.connect(frontEnd_);
  for (const auto *reg :
       {&kOtg0TestPatternControl, &kOtg0TestPatternColor, &kOtg0TestPatternParameters}) {
    mmio_.write(place(*reg, kOtgStride), 0);
  }
  link.unblank(frontEnd_, timing_.pixelClockKhz, dpSettings_->link);
  co_return true;
}

uint32_t Pipe::endpointRead(uint8_t index) {
  mmio_.write(at(kAzEndpointIndex, frontEnd_, kAzEndpointStride), index);
  return mmio_.read(at(kAzEndpointData, frontEnd_, kAzEndpointStride));
}

void Pipe::endpointWrite(uint8_t index, uint32_t value) {
  mmio_.write(at(kAzEndpointIndex, frontEnd_, kAzEndpointStride), index);
  mmio_.write(at(kAzEndpointData, frontEnd_, kAzEndpointStride), value);
}

// dce_aud_hw_init's rates and power states, shared by every endpoint and written through the
// first, which amdgpu sets at each hardware initialization and firmware had set already on the
// laptop; then for this display dce_aud_wall_dto_setup's DTO for HDMI, fed by the pipe's timing
// generator, enc1_se_hdmi_audio_setup's audio formatter, clock regeneration and channel status
// with the endpoint of the DIG's instance as its source, and dce_aud_az_configure's description of
// the display, in the order amdgpu wrote them, each register read and written back as amdgpu's
// field updates do.
void Pipe::setUpAudio(const SinkAudio &sink) {
  auto plan = planAudio(sink, timing_);
  mmio_.write(kAzEndpointIndex, endpoint::kHotPlugControl);
  auto first = mmio_.read(kAzEndpointData);
  mmio_.write(kAzEndpointData, first | endpoint::kClockGatingDisable);
  mmio_.modify(kAzSupportedSizeRates, kAzRateCapabilities, kAzRates);
  mmio_.modify(kAzPowerStates, 0, kAzClockStop | kAzEpss);
  mmio_.write(kAzEndpointIndex, endpoint::kHotPlugControl);
  mmio_.write(kAzEndpointData, first & ~endpoint::kClockGatingDisable);

  mmio_.modify(kDccgAudioDtoSource, kDccgAudioDto0SourceSelect | kDccgAudioDtoSelect, instance_);
  mmio_.write(kDccgAudioDto0Module, plan.dtoModule);
  mmio_.write(kDccgAudioDto0Phase, plan.dtoPhase);

  mmio_.modify(dig(kAfmtCntl), 0, kAfmtAudioClockEnable);
  mmio_.modify(dig(kHdmiAudioPacketControl), kHdmiAudioDelay, kHdmiAudioDelayEnabled);
  mmio_.modify(dig(kAfmtAudioPacketControl), 0, kAfmt60958CsUpdate);
  mmio_.modify(dig(kAfmtAudioPacketControl2), kAfmtAudioLayoutOverride | kAfmt60958OsfOverride, 0);
  mmio_.modify(dig(kHdmiAcrPacketControl),
               kHdmiAcrAutoSend | kHdmiAcrSource | kHdmiAcrAudioPriority, kHdmiAcrAutoSend);
  unsigned pair = 0;
  for (const auto &rate : {plan.at32, plan.at44, plan.at48}) {
    mmio_.modify(dig(at(kHdmiAcr32, 2 * pair, 1)), kHdmiAcrCts, rate.cts << kHdmiAcrCtsShift);
    mmio_.modify(dig(at(kHdmiAcr32, 2 * pair + 1, 1)), kHdmiAcrN, rate.n);
    ++pair;
  }
  // Left is channel 1, right 2, and the rest 3 to 8, with the clock's accuracy level II.
  mmio_.modify(dig(kAfmt60958[0]), kAfmt60958ChannelNumber | kAfmt60958ClockAccuracy,
               1u << kAfmt60958ChannelNumberShift);
  mmio_.modify(dig(kAfmt60958[1]), kAfmt60958ChannelNumber, 2u << kAfmt60958ChannelNumberShift);
  mmio_.modify(dig(kAfmt60958[2]), kAfmt60958ChannelNumbers, 0x00876543);
  mmio_.write(dig(kAfmtAudioSrcControl), frontEnd_);
  mmio_.modify(dig(kAfmtAudioPacketControl2), kAfmtAudioChannelEnable,
               plan.channels << kAfmtAudioChannelEnableShift);

  // The endpoint, with its clock held on while it is written.
  auto control = endpointRead(endpoint::kHotPlugControl);
  endpointWrite(endpoint::kHotPlugControl, control | endpoint::kClockGatingDisable);
  auto speakers = endpointRead(endpoint::kChannelSpeaker);
  speakers &= ~(endpoint::kSpeakerAllocation | endpoint::kHdmiConnection | endpoint::kDpConnection |
                endpoint::kExtraConnectionFirst | endpoint::kLfePlaybackLevel);
  endpointWrite(endpoint::kChannelSpeaker,
                speakers | plan.speakerAllocation | endpoint::kHdmiConnection);
  auto acp = endpointRead(endpoint::kAcpData) & ~endpoint::kSupportsAi;
  endpointWrite(endpoint::kAcpData, acp | (plan.supportsAi ? endpoint::kSupportsAi : 0));
  for (unsigned index = 0; index < endpoint::kAudioDescriptors; ++index) {
    if (plan.descriptors[index]) {
      endpointWrite(static_cast<uint8_t>(endpoint::kAudioDescriptor0 + index),
                    *plan.descriptors[index]);
    }
  }
  auto hbr = endpointRead(endpoint::kHbr) & ~endpoint::kHbrCapable;
  endpointWrite(endpoint::kHbr, hbr | (plan.hbrCapable ? endpoint::kHbrCapable : 0));
  auto lipsync = endpointRead(endpoint::kLipsync) & ~endpoint::kVideoLipsync;
  endpointWrite(endpoint::kLipsync, lipsync | plan.videoLatency);
  lipsync = endpointRead(endpoint::kLipsync) & ~endpoint::kAudioLipsync;
  endpointWrite(endpoint::kLipsync, lipsync | (uint32_t{plan.audioLatency} << 8));
  for (unsigned index = 0; index < endpoint::kSinkInfos; ++index) {
    endpointWrite(static_cast<uint8_t>(endpoint::kSinkInfo0 + index), plan.sinkInfo[index]);
  }
  control = endpointRead(endpoint::kHotPlugControl);
  endpointWrite(endpoint::kHotPlugControl, control & ~endpoint::kClockGatingDisable);
  audible_ = true;
  auto rates = (plan.descriptors[0].value_or(0) >> 8) & 0xff;
  base::logInfo("Pipe %u sends sound to %s through audio endpoint %u: LPCM up to %u channels, "
                "rates %02x, speakers %02x.",
                instance_, sink.name.empty() ? "its display" : sink.name.c_str(), frontEnd_,
                (plan.descriptors[0].value_or(0) & 7) + 1, rates, plan.speakerAllocation);
}

// dce110_enable_audio_stream: the SMU's workaround for the HDA function's power state, which
// amdgpu sends before every enable, dce_aud_az_enable, then enc1_se_audio_mute_control letting
// samples through.
void Pipe::startAudio() {
  if (!audible_) {
    return;
  }
  mmio_.modify(dig(kAfmtCntl), 0, kAfmtAudioClockEnable);
  auto restored = Smu(mmio_).send(smu10::kSetRccPfcPmeRestoreRegister);
  if (!restored.ok()) {
    base::logWarning("The SMU answered SetRccPfcPmeRestoreRegister with %s (%x).",
                     Smu::describe(restored.response), restored.response);
  }
  auto control = endpointRead(endpoint::kHotPlugControl);
  endpointWrite(endpoint::kHotPlugControl,
                control | endpoint::kClockGatingDisable | endpoint::kAudioEnabled);
  endpointWrite(endpoint::kHotPlugControl,
                (control | endpoint::kAudioEnabled) & ~endpoint::kClockGatingDisable);
  mmio_.modify(dig(kAfmtAudioPacketControl), 0, kAfmtAudioSampleSend);
}

// dce110_disable_audio_stream's first half: samples held back and the formatter's clock off.
void Pipe::muteAudio() {
  if (!audible_) {
    return;
  }
  mmio_.modify(dig(kAfmtAudioPacketControl), kAfmtAudioSampleSend, 0);
  mmio_.modify(dig(kAfmtCntl), kAfmtAudioClockEnable, 0);
}

// dce_aud_az_disable, once the link is off: the codec sees the display go.
void Pipe::stopAudio() {
  if (!audible_) {
    return;
  }
  auto control = endpointRead(endpoint::kHotPlugControl);
  endpointWrite(endpoint::kHotPlugControl, control | endpoint::kClockGatingDisable);
  control = (control | endpoint::kClockGatingDisable) & ~endpoint::kAudioEnabled;
  endpointWrite(endpoint::kHotPlugControl, control);
  endpointWrite(endpoint::kHotPlugControl, control & ~endpoint::kClockGatingDisable);
}

// dcn10_program_pipe for a linear 32-bit surface shown whole and unscaled, under the timing
// generator's update lock: the pipe's power and clocks, the system aperture the first pipe uses,
// the schedule's requests and deadlines, the DPP's format and bypasses, the MPCC feeding the output
// pipe, the surface, and unless `show` is false, the picture unblanked.
base::Async<bool> Pipe::showPlane(const Schedule &schedule, uint64_t surface, uint32_t pitch,
                                  bool show) {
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
    if (setting.mask == ~0u) {
      mmio_.write(place(setting.reg, kHubpStride), setting.value);
    } else {
      mmio_.modify(place(setting.reg, kHubpStride), setting.mask, setting.value & setting.mask);
    }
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
  const auto &matrix = signal_.format.encoding == Encoding::kRgb ? kOcscIdentity
                       : signal_.hdr                             ? kOcscYcbcr2020
                                                                 : kOcscYcbcr709;
  for (unsigned index = 0; index < std::size(matrix); ++index) {
    mmio_.write(at(place(kCm0OcscC11C12, kDppStride), index, 1), matrix[index]);
  }
  mmio_.write(place(kCm0OcscControl, kDppStride), kOcscMode);

  mmio_.write(place(kHubp0SurfaceControl, kHubpStride), 0);
  mmio_.write(place(kHubp0AddrConfig, kHubpStride), 0);
  mmio_.write(place(kHubp0TilingConfig, kHubpStride), kTilingLinear);
  mmio_.write(place(kHubp0SurfacePitch, kHubpStride), pitch - 1);
  mmio_.write(place(kHubp0SurfaceConfig, kHubpStride), kSurfaceFormatArgb8888);
  mmio_.modify(place(kHubpret0Control, kHubpStride), kCrossbarAlphaCbCrMask, kCrossbarArgb);
  mmio_.write(place(kHubp0FlipControl, kHubpStride), 0);
  mmio_.write(place(kHubp0SurfaceAddressHigh, kHubpStride), static_cast<uint32_t>(surface >> 32));
  mmio_.write(place(kHubp0SurfaceAddress, kHubpStride), static_cast<uint32_t>(surface));
  if (show) {
    mmio_.modify(hubp, kHubpBlankEnable | kHubpTtuDisable, 0);
  }

  mmio_.write(place(kCm0HdrMultCoef, kDppStride), kHdrMultIdentity);
  mmio_.modify(place(kCm0CmoutControl, kDppStride), kCmoutRoundingMask, kCmoutRounding);
  mmio_.write(place(kCm0Control, kDppStride), kCmControl);
  mmio_.write(place(kCm0DgamControl, kDppStride), 0);
  mmio_.write(place(kCm0RgamControl, kDppStride), 0);

  if (show) {
    mmio_.modify(place(kOtg0BlankControl, kOtgStride), kOtgBlankDataEnable, 0);
  }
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
  if (dp_) {
    uint8_t status[6] = {};
    auto read = dp_->aux().read(dp::dpcd::kLaneStatus, status);
    base::logInfo("Pipe %u's DisplayPort stream %08x; the sink's lane status %s%02x %02x, "
                  "alignment %02x, sink %02x.",
                  instance_, mmio_.read(dig(kDpVidStreamCntl)), read ? "" : "unread, ", status[0],
                  status[1], status[2], status[3]);
  }
  if ((hubpState & kHubpUnderflowStatus) || (optc & kOptcUnderflowOccurred)) {
    base::logWarning("Pipe %u underflowed after it was lit.", instance_);
    mmio_.modify(hubp, 0, kHubpUnderflowClear);
    mmio_.modify(place(kOdm0InputGlobalControl, kOdmStride), 0, kOptcUnderflowClear);
  }
  co_return true;
}

void Pipe::budget(const Bandwidth &bandwidth) {
  if (aloneWatermarks_.empty()) {
    for (unsigned index = 0; index < kWatermarksPerSet; ++index) {
      aloneWatermarks_.push_back(mmio_.read(at(kDchubbubWatermarkA, index, 1)));
    }
    aloneWatermarks_.push_back(mmio_.read(kDchubbubArbSatLevel));
    aloneWatermarks_.push_back(mmio_.read(kDchubbubArbDfReqOutstand));
  }
  setClocks(static_cast<uint32_t>(bandwidth.pipes.size()), megahertzFor(bandwidth.fabricKhz),
            megahertzFor(bandwidth.displayControllerKhz), megahertzFor(bandwidth.displayClockKhz),
            megahertzFor(bandwidth.deepSleepKhz));
  std::vector<uint32_t> watermarks(std::begin(bandwidth.watermarks),
                                   std::end(bandwidth.watermarks));
  watermarks.push_back(kArbSatLevel);
  watermarks.push_back((aloneWatermarks_[kWatermarksPerSet + 1] & ~kArbMinRequestsOutstandingMask) |
                       kArbMinRequestsOutstanding);
  writeWatermarks(watermarks);
}

base::Async<bool> Pipe::light(const DisplayPath &path, const std::string &name,
                              const display::Timing &timing, const Bandwidth &bandwidth,
                              const Schedule &schedule, uint64_t surface, uint32_t pitch,
                              const std::optional<SinkAudio> &audio,
                              const std::optional<DisplayPortLink::Settings> &dp,
                              const Signal &signal) {
  path_ = path;
  timing_ = timing;
  frontEnd_ = path.transmitter;
  audible_ = false;
  dp_.reset();
  dpSettings_ = dp;
  signal_ = signal;
  if (dp) {
    dp_.emplace(executor_, mmio_, bios_, path, name);
  }
  auto refresh = timing.refreshMillihertz();
  base::logInfo("Lighting pipe %u: %ux%u at %u.%03u Hz, %u kHz, over UNIPHY %c as %s, in %s%s.",
                instance_, timing.width, timing.height, refresh / 1000, refresh % 1000,
                timing.pixelClockKhz, static_cast<char>('A' + path.transmitter),
                dp ? ("DisplayPort, " + dp->link.describe()).c_str() : "HDMI",
                signal.format.describe(), signal.hdr ? ", HDR10" : "");
  if (signal.hdr) {
    base::logInfo("%s is told of HDR content up to %.0f cd/m².", name.c_str(), signal.hdr->peak);
  }

  mmio_.modify(kBiosScratch6, 0, kBiosCriticalState);
  budget(bandwidth);
  if (audio && !dp) {
    setUpAudio(*audio);
  }

  lit_ = true;
  auto ok = co_await startTiming(schedule);
  ok = ok && (dp ? co_await startDpStream() : startStream());
  linked_ = ok;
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

base::Async<bool> Pipe::lightPanel(Panel &panel, const Bandwidth &bandwidth,
                                   const Schedule &schedule, uint64_t surface, uint32_t pitch,
                                   bool show) {
  path_ = panel.path();
  timing_ = panel.mode();
  frontEnd_ = instance_;
  panel_ = &panel;
  signal_ = {};
  auto refresh = timing_.refreshMillihertz();
  base::logInfo("Lighting pipe %u: %ux%u at %u.%03u Hz, %u kHz, over UNIPHY %c as eDP.", instance_,
                timing_.width, timing_.height, refresh / 1000, refresh % 1000,
                timing_.pixelClockKhz, static_cast<char>('A' + path_.transmitter));

  mmio_.modify(kBiosScratch6, 0, kBiosCriticalState);
  budget(bandwidth);
  lit_ = true;
  auto timed = co_await startTiming(schedule);
  auto streamed = timed && co_await panel.startStream();
  auto shown = timed && co_await showPlane(schedule, surface, pitch, show);
  mmio_.modify(kBiosScratch6, kBiosCriticalState, 0);
  panel_ = nullptr;
  if (!timed || !streamed || !shown) {
    base::logError("Pipe %u did not light the panel: %s.", instance_,
                   !timed      ? "its timing did not start"
                   : !streamed ? "its link did not come up"
                               : "its plane was not programmed");
  }
  co_await report();
  co_return timed && streamed && shown;
}

base::Async<bool> Pipe::putOutFirmware(const DisplayPath &path, unsigned frontEnd,
                                       uint32_t pixelClockKhz) {
  path_ = path;
  frontEnd_ = frontEnd;
  timing_ = {};
  timing_.pixelClockKhz = pixelClockKhz;
  signal_ = {};
  lit_ = true;
  linked_ = true;
  // DIG_BE_CNTL's mode is 0 for DisplayPort.
  auto displayPort = (mmio_.read(link(kDigBeCntl)) & kDigMode) == 0;
  dp_.reset();
  dpSettings_.reset();
  if (displayPort) {
    dp_.emplace(executor_, mmio_, bios_, path, "the display firmware lit");
  }
  base::logInfo("Putting out the display firmware lit on pipe %u through UNIPHY %c and DIG %u, "
                "over %s.",
                instance_, static_cast<char>('A' + path.transmitter), frontEnd,
                displayPort ? "DisplayPort" : "TMDS");
  mmio_.modify(kBiosScratch6, 0, kBiosCriticalState);
  co_await blankPlane();
  co_await stopStream();
  co_await stopTiming();
  mmio_.modify(kBiosScratch6, kBiosCriticalState, 0);
  lit_ = false;
  frontEnd_ = instance_;
  dp_.reset();
  co_return true;
}

// As core_link_disable_stream stops an HDMI link: AVMUTE sent until the sink has seen it, the DIG
// let go of its front end, then the PHY off (disable_link_output).
base::Async<bool> Pipe::stopLink() {
  if (!lit_ || !linked_) {
    co_return true;
  }
  linked_ = false;
  // core_link_disable_stream for DisplayPort: the stream stopped at a vertical blank, the sink told
  // to sleep and the PHY off (dp_disable_link_phy), and the DIG let go of its front end.
  if (dp_) {
    co_await dp_->blank(frontEnd_);
    // enc1_stream_encoder_stop_dp_info_packets.
    if (signal_.hdr) {
      mmio_.write(dig(kDpSecCntl), 0);
    }
    dp_->disable();
    dp_->disconnect(frontEnd_);
    base::logInfo("Pipe %u's link is off, so its display can sleep.", instance_);
    co_return true;
  }
  mmio_.modify(dig(kHdmiGc), 0, kHdmiGcAvmute);
  co_await sleep(std::chrono::duration_cast<std::chrono::microseconds>(kAvmuteSettle));
  muteAudio();
  mmio_.modify(link(kDigBeCntl), (1u << frontEnd_) << kDigFeSourceSelectShift, 0);
  transmitter(atom::kActionDisable, "stopping the monitor's PHY");
  stopAudio();
  base::logInfo("Pipe %u's link is off, so its display can sleep.", instance_);
  co_return true;
}

// As lighting starts it: the PHY on, the DIG's front end connected again, which the transmitter's
// enable disconnects, and the mute lifted; or a DisplayPort link trained again and its stream
// unblanked.
base::Async<bool> Pipe::startLink() {
  if (!lit_ || linked_) {
    co_return true;
  }
  if (dp_) {
    startDpPackets();
    if (!co_await dp_->train(*dpSettings_, kTrainingAttempts)) {
      co_return false;
    }
    dp_->connect(frontEnd_);
    dp_->unblank(frontEnd_, timing_.pixelClockKhz, dpSettings_->link);
    linked_ = true;
    base::logInfo("Pipe %u's link is on again.", instance_);
    co_return true;
  }
  auto connected = (1u << frontEnd_) << kDigFeSourceSelectShift;
  auto backEnd = link(kDigBeCntl);
  // A sink that slept may have forgotten its SCDC configuration.
  (void)setUpSink();
  mmio_.modify(backEnd, 0, connected);
  if (!transmitter(atom::kActionEnable, "starting the monitor's PHY again")) {
    co_return false;
  }
  mmio_.modify(backEnd, kDigFeSourceSelect, connected);
  startAudio();
  mmio_.modify(dig(kHdmiGc), kHdmiGcAvmute, 0);
  linked_ = true;
  base::logInfo("Pipe %u's link is on again.", instance_);
  co_return true;
}

base::Async<bool> Pipe::restoreLink() {
  if (!lit_ || !linked_ || !dp_ || !dp_->lost(dpSettings_->link.lanes)) {
    co_return true;
  }
  base::logInfo("Pipe %u's link lost its training; training it again.", instance_);
  co_await stopLink();
  co_return co_await startLink();
}

base::Async<bool> Pipe::putOut() {
  if (!lit_) {
    co_return true;
  }
  base::logInfo("Putting pipe %u out.", instance_);
  mmio_.modify(kBiosScratch6, 0, kBiosCriticalState);
  co_await blankPlane();
  // Once the frame has gone, the pipe's clocks off and its power gated.
  mmio_.modify(place(kHubp0ClkCntl, kHubpStride), kHubpClockEnable, 0);
  mmio_.modify(place(kDppTop0Control, kDppStride), kDppClockEnable, 0);
  co_await powerDomains(false);
  co_await stopStream();
  co_await stopTiming();
  setClocks(1, Panel::kMinFabricClock, Panel::kMinDcefClock, aloneDisplayClockMhz_,
            Panel::kMinDeepSleepDcefClock);
  writeWatermarks(aloneWatermarks_);
  mmio_.modify(kBiosScratch6, kBiosCriticalState, 0);
  lit_ = false;
  dp_.reset();
  co_return true;
}

// dcn10_plane_atomic_disconnect: black at the next frame, the MPCC out of the output pipe and the
// fetch blanked, and the frame waited out.
base::Async<bool> Pipe::blankPlane() {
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
  co_return true;
}

// core_link_disable_stream: the link stopped, if a blank had not stopped it, then HDMI's packets.
base::Async<bool> Pipe::stopStream() {
  co_await stopLink();
  if (!dp_) {
    for (const auto &reg : kHdmiGenericPacketControl) {
      mmio_.write(dig(reg), 0);
    }
  }
  // The packet memory's power back as it was before the stream started.
  if (packetMemory_) {
    auto memoryShift = kHdmiMemPwrShift + kHdmiMemPwrStride * frontEnd_;
    mmio_.modify(kDioMemPwrCtrl, kHdmiMemPwr << memoryShift, *packetMemory_ << memoryShift);
    packetMemory_.reset();
  }
  co_return true;
}

// optc1_disable_crtc, then the generator's clocks and the PHY's PLL off. A DisplayPort stream's
// clock is the DP DTO, which dce110_clock_source_power_down leaves.
base::Async<bool> Pipe::stopTiming() {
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
  if (!dp_) {
    pixelClock(0, "powering the monitor's PLL down");
  }
  co_return true;
}

PipeLighting::PipeLighting(base::Executor &executor, const Mmio &mmio, VideoBios &bios,
                           CarveOutHeap &heap, const ClockLevels &levels,
                           uint32_t panelPixelClockKhz, uint32_t panelDisplayClockMhz,
                           uint32_t dpReferenceHz)
    : executor_(executor), mmio_(mmio), bios_(bios),
      pipe_(executor, mmio, bios, kLightingPipe, panelDisplayClockMhz, dpReferenceHz),
      presenter_(executor, mmio, kLightingPipe), heap_(heap), levels_(levels),
      panelPixelClockKhz_(panelPixelClockKhz) {
  // The cursor's images for as long as the driver runs, as the panel's. Without them the output
  // answers kNoCall for the cursor, and the compositor draws its own.
  if (auto memory = heap_.allocate(Presenter::kCursorMemory, kCursorBytes)) {
    presenter_.giveCursorMemory(*memory);
  } else {
    base::logWarning("No frame buffer memory for pipe %u's cursor images.", kLightingPipe);
  }
}

PipePlan planPipe(std::span<const FetchedDisplay> displays, size_t index,
                  const ClockLevels &levels) {
  PipePlan result;
  result.bandwidth = calculateBandwidth(displays, levels);
  if (!result.bandwidth.supported) {
    return result;
  }
  result.schedule = result.bandwidth.pipes[index];

  // Every display in `tiling`, a compressed one with the metadata a surface of its width has.
  auto add = [&](SurfaceTiling tiling, std::vector<Schedule::Setting> &deadlines,
                 std::string &why) {
    std::vector<FetchedDisplay> changed(displays.begin(), displays.end());
    for (auto &display : changed) {
      display.tiling = tiling;
      display.metaPitch =
          (tiling == SurfaceTiling::kCompressed) ? TiledFormat::metaPitch(display.timing.width) : 0;
    }
    auto name = std::string(tiling == SurfaceTiling::kCompressed ? "compressed" : "tiled");
    auto other = calculateBandwidth(changed, levels);
    if (!other.supported) {
      why = "the hub cannot fetch " + name + " surfaces in time at this mode (" + other.why + ")";
      return;
    }
    const auto &schedule = other.pipes[index];
    result.bandwidth = covering(result.bandwidth, other);
    if ((schedule.vstartup != result.schedule.vstartup) ||
        (schedule.vupdate != result.schedule.vupdate) ||
        (schedule.vready != result.schedule.vready)) {
      why = "a " + name + " surface would start its fetch elsewhere in the frame";
    } else {
      deadlines = schedule.hub;
    }
  };
  add(SurfaceTiling::kTiled, result.tiledDeadlines, result.tiledWhy);
  add(SurfaceTiling::kCompressed, result.compressedDeadlines, result.compressedWhy);
  return result;
}

// The panel's mode as it is lit in the first timing generator, beside `timing`, each in a linear
// surface.
std::vector<FetchedDisplay> PipeLighting::displaysWith(const display::Timing &timing, bool hdmi,
                                                       unsigned bits) const {
  TimingRegisters registers;
  registers.horizontalTotal = mmio_.read(kOtg0HTotal);
  registers.horizontalSync = mmio_.read(kOtg0HSyncA);
  registers.horizontalBlank = mmio_.read(kOtg0HBlankStartEnd);
  registers.horizontalSyncNegative = mmio_.read(kOtg0HSyncACntl);
  registers.verticalTotal = mmio_.read(kOtg0VTotal);
  registers.verticalSync = mmio_.read(kOtg0VSyncA);
  registers.verticalBlank = mmio_.read(kOtg0VBlankStartEnd);
  registers.verticalSyncNegative = mmio_.read(kOtg0VSyncACntl);
  return {
      {timingOf(registers, panelPixelClockKhz_), false, SurfaceTiling::kLinear, 0},
      {timing, hdmi, SurfaceTiling::kLinear, 0, bits},
  };
}

base::Async<SystemCallError> PipeLighting::light(const Connector &connector,
                                                 const display::Timing &timing,
                                                 const std::optional<dp::Link> &link, bool hdr,
                                                 Surface &surface) {
  if (pipe_.lit() && (owner_ != connector.identifier)) {
    co_return SystemCallError::kOutOfBounds;
  }
  auto refresh = timing.refreshMillihertz();
  // A DisplayPort display at the slowest link that carries the mode, within what training found,
  // as decide_dp_link_settings chooses it.
  auto edid = display::parseEdid(connector.edid);
  auto route = edid ? routeFor(connector, *edid, timing, link, hdr) : std::nullopt;
  if (!route || (!connector.tmds() && !route->link)) {
    base::logInfo("%s: not lighting %ux%u at %u.%03u Hz (%u kHz)%s: %s.", connector.name.c_str(),
                  timing.width, timing.height, refresh / 1000, refresh % 1000, timing.pixelClockKhz,
                  hdr ? " in HDR" : "",
                  !connector.tmds() && !connector.sink
                      ? "no HDMI adaptor or DisplayPort sink answered"
                      : "its link does not carry it");
    co_return SystemCallError::kNoCall;
  }
  auto tmds = connector.tmds();
  const auto &signal = route->signal;
  std::optional<DisplayPortLink::Settings> dp;
  if (route->link) {
    dp = settingsFor(connector, *route->link);
  }

  // The pipe is lit on a linear surface, and its Presenter may flip it to a tiled one.
  auto plan = planPipe(displaysWith(timing, tmds, signal.format.bits), kLightingPipe, levels_);
  const auto &bandwidth = plan.bandwidth;
  const auto &schedule = plan.schedule;
  if (!bandwidth.supported) {
    base::logInfo("%s: not lighting %ux%u at %u.%03u Hz (%u kHz) beside the panel: %s.",
                  connector.name.c_str(), timing.width, timing.height, refresh / 1000,
                  refresh % 1000, timing.pixelClockKhz, bandwidth.why.c_str());
    co_return SystemCallError::kNoCall;
  }
  if (!plan.tiledWhy.empty()) {
    base::logWarning("%s: %s; a tiled buffer is fetched to the linear surface's deadlines.",
                     connector.name.c_str(), plan.tiledWhy.c_str());
  }
  if (!plan.compressedWhy.empty()) {
    base::logWarning("%s: %s; a compressed buffer is fetched to an uncompressed surface's "
                     "deadlines.",
                     connector.name.c_str(), plan.compressedWhy.c_str());
  }
  base::logInfo("%s: %ux%u at %u.%03u Hz beside the panel at voltage level %u: display clock "
                "%u kHz, display controller %u kHz (deep sleep %u), fabric %u kHz; watermarks "
                "%u/%u/%u/%u/%u ns.",
                connector.name.c_str(), timing.width, timing.height, refresh / 1000, refresh % 1000,
                bandwidth.voltageLevel, bandwidth.displayClockKhz, bandwidth.displayControllerKhz,
                bandwidth.deepSleepKhz, bandwidth.fabricKhz, bandwidth.watermarkNs[0],
                bandwidth.watermarkNs[1], bandwidth.watermarkNs[2], bandwidth.watermarkNs[3],
                bandwidth.watermarkNs[4]);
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
  // Sound only for a display whose EDID says it takes some, as amdgpu gives a stream audio only
  // where its sink lists audio modes, and only over TMDS (see HDMI audio in the README).
  std::optional<SinkAudio> audio;
  if (tmds) {
    audio = sinkAudio(*edid);
  }
  if (!co_await pipe_.light(connector.path, connector.name, timing, bandwidth, schedule,
                            surface_->gpu, pitch, audio, dp, signal)) {
    heap_.free(*surface_);
    surface_.reset();
    owner_ = 0;
    co_return SystemCallError::kUnexpected;
  }
  timing_ = timing;
  tmds_ = tmds;
  bits_ = signal.format.bits;
  presenter_.setDeadlines(schedule.hub, std::move(plan.tiledDeadlines),
                          std::move(plan.compressedDeadlines));
  presenter_.start({timing.width, timing.height, pitch, surface_->gpu}, timing.pixelClockKhz);
  surface.cpu = surface_->cpu;
  surface.pitch = pitch;
  co_return SystemCallError::kSuccess;
}

std::optional<FetchedDisplay> PipeLighting::shown() const {
  if (!owner_ || !pipe_.lit()) {
    return std::nullopt;
  }
  return FetchedDisplay{timing_, tmds_, SurfaceTiling::kLinear, 0, bits_};
}

base::Async<bool> PipeLighting::putOut(const Connector &connector) {
  if (owner_ != connector.identifier) {
    co_return true;
  }
  co_await presenter_.stop();
  co_await pipe_.putOut();
  if (surface_) {
    heap_.free(*surface_);
    surface_.reset();
  }
  owner_ = 0;
  co_return true;
}

base::Async<bool> PipeLighting::powerLink(const Connector &connector, bool on) {
  if (owner_ != connector.identifier) {
    co_return true;
  }
  if (on) {
    co_return co_await pipe_.startLink();
  }
  co_return co_await pipe_.stopLink();
}

base::Async<std::optional<dp::Link>> PipeLighting::verifyLink(const Connector &connector) {
  auto max = connector.maxLink();
  if (!max || !dp::trainable(*max)) {
    co_return std::nullopt;
  }
  if (pipe_.lit() && (owner_ == connector.identifier)) {
    base::logWarning("%s: not training its link while it is lit.", connector.name.c_str());
    co_return std::nullopt;
  }
  auto started = std::chrono::steady_clock::now();
  DisplayPortLink link(executor_, mmio_, bios_, connector.path, connector.name);
  std::optional<dp::Link> verified;
  if (link.initialize()) {
    verified = co_await link.verify(settingsFor(connector, *max));
  }
  auto took = std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - started)
                  .count();
  if (verified) {
    base::logInfo("%s: its link trained at %s (of %s) in %lld ms.", connector.name.c_str(),
                  verified->describe().c_str(), max->describe().c_str(),
                  static_cast<long long>(took));
  } else {
    base::logWarning("%s: its link did not train at any rate or lane count up to %s (%lld ms).",
                     connector.name.c_str(), max->describe().c_str(), static_cast<long long>(took));
  }
  co_return verified;
}

base::Async<bool> PipeLighting::restoreLink(const Connector &connector) {
  if (owner_ != connector.identifier) {
    co_return true;
  }
  co_return co_await pipe_.restoreLink();
}

Presenter *PipeLighting::presenter(const Connector &connector) {
  return ((owner_ == connector.identifier) && presenter_.lit()) ? &presenter_ : nullptr;
}

// A suspend puts the pipe out with no owner, keeping the cursor of the display it showed.
void PipeLighting::forgetCursor(const Connector &connector) {
  if ((owner_ == 0) || (owner_ == connector.identifier)) {
    presenter_.forgetCursor();
  }
}
} // namespace desktop::amdgpu
