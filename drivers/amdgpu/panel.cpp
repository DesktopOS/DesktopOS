/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU built-in panel
 *   Desktop Drivers
 **********************************************************/
#include "panel.h"

#include "dcn.h"
#include "smu.h"

#include <algorithm>
#include <base/log.h>
#include <base/timer.h>
#include <bit>
#include <cstdio>
#include <unistd.h>

namespace desktop::amdgpu {
namespace {

// atom_master_list_of_command_functions_v2_1's indexes, and the versions of their parameter
// structures this driver fills, which amdgpu's display core takes on DCN 1.0.
constexpr unsigned kAsicInit = 0;
constexpr unsigned kSetPixelClock = 12;
constexpr unsigned kEnableDispPowerGating = 13;
constexpr unsigned kTransmitterControl = 76;

// ATOM_TRANSMITTER_ACTION_*.
constexpr uint8_t kActionDisable = 0;
constexpr uint8_t kActionEnable = 1;
constexpr uint8_t kActionBacklightOff = 2;
constexpr uint8_t kActionBacklightOn = 3;
constexpr uint8_t kActionInit = 7;
constexpr uint8_t kActionSetupVoltageSwing = 11;
constexpr uint8_t kActionPowerOn = 12;
constexpr uint8_t kActionPowerOff = 13;
// ATOM_TRANSMITTER_DIGMODE_V6_DP, and _DVI, which is what amdgpu's panel power control passes,
// since it names no signal.
constexpr uint8_t kDigModeDp = 0;
constexpr uint8_t kDigModeUnnamed = 2;
// What amdgpu passes as the lane count for actions that are not about the link.
constexpr uint8_t kAllLanes = 4;

// enable_disp_power_gating's actions (ATOM_DISABLE, ATOM_INIT), and the pipes it initializes.
constexpr uint8_t kPipeDisable = 0;
constexpr uint8_t kPipeInit = 7;
constexpr unsigned kPipes = 4;

// set_pixel_clock_parameter_v1_7's clock source for a DP stream (ATOM_DP_DTO), and its encoder
// mode (ATOM_ENCODER_MODE_DP).
constexpr uint8_t kPllDpDto = 11;
constexpr uint8_t kEncoderModeDp = 0;

// The DPCD (drm_dp.h).
constexpr uint32_t kDpcdReceiverCapabilities = 0x000;
constexpr size_t kMaxLaneCount = 2;
constexpr size_t kMaxDownspread = 3;
constexpr size_t kEdpConfigurationCap = 0x0d;
constexpr size_t kTrainingAuxReadInterval = 0x0e;
constexpr uint32_t kDpcdLinkBwSet = 0x100;
constexpr uint32_t kDpcdLaneCountSet = 0x101;
constexpr uint32_t kDpcdTrainingPatternSet = 0x102;
constexpr uint32_t kDpcdTrainingLane0Set = 0x103;
constexpr uint32_t kDpcdDownspreadCtrl = 0x107;
constexpr uint32_t kDpcdChannelCodingSet = 0x108;
constexpr uint32_t kDpcdEdpConfigurationSet = 0x10a;
constexpr uint32_t kDpcdLaneStatus = 0x202;
constexpr uint32_t kDpcdSinkStatus = 0x205;
constexpr uint32_t kDpcdSetPower = 0x600;
constexpr uint32_t kDpcdEdpRevision = 0x700;
constexpr uint8_t kEnhancedFraming = 0x80;
constexpr uint8_t kLaneCountMask = 0x1f;
constexpr uint8_t kTps3Supported = 0x40;
constexpr uint8_t kAlternateScramblerReset = 0x01;
constexpr uint8_t kPowerD0 = 1;
constexpr uint8_t kPowerD3 = 2;
constexpr uint8_t kScramblingDisable = 0x20;
constexpr uint8_t kChannelCoding8b10b = 1;
constexpr uint8_t kEdp12 = 1;
// Per lane in LANEx_y_STATUS, a nibble each.
constexpr uint8_t kCrDone = 0x1;
constexpr uint8_t kChannelEqDone = 0x2;
constexpr uint8_t kSymbolLocked = 0x4;
constexpr uint8_t kInterlaneAlignDone = 0x01;
constexpr uint8_t kReceivePort0Ready = 0x01;
// TRAINING_LANEx_SET.
constexpr uint8_t kMaxSwingReached = 0x04;
constexpr unsigned kPreEmphasisShift = 3;
constexpr uint8_t kMaxPreEmphasisReached = 0x20;
constexpr uint8_t kMaxLevel = 3;

// DP_DPHY_TRAINING_PATTERN_SEL's TPS1, TPS2 and TPS3.
constexpr uint32_t kPattern1 = 0;
constexpr uint32_t kPattern2 = 1;
constexpr uint32_t kPattern3 = 2;

// dc_link_dp.c's limits: attempts at the whole training, the clock recovery loop's attempts in all
// and at one voltage swing, and the equalization loop's.
constexpr unsigned kTrainingAttempts = 4;
constexpr unsigned kMaxClockRecoveryTries = 10;
constexpr unsigned kMaxSameSwingTries = 5;
constexpr unsigned kMaxEqualizationTries = 6;
constexpr auto kTrainingRetryDelay = std::chrono::milliseconds(50);

// DP's link rate unit, 0.27 Gbps, as a symbol clock in kHz.
constexpr uint32_t kLinkRateUnitKhz = 27000;

// eDP's power sequencing, as dce110_edp_power_control and dce110_edp_wait_for_hpd_ready keep it: at
// least 500 ms off (T12), and up to 300 ms for hot plug detect to rise after power on.
constexpr auto kPanelOffMinimum = std::chrono::milliseconds(500);
constexpr auto kHpdTimeout = std::chrono::milliseconds(300);
constexpr auto kHpdPoll = std::chrono::milliseconds(10);
// edp_receiver_ready_T7 and _T9.
constexpr auto kSinkReadyTimeout = std::chrono::milliseconds(50);
constexpr auto kSinkIdleTimeout = std::chrono::microseconds(5000);

// optc1_disable_crtc's wait for the timing generator to stop, and enc1_stream_encoder_dp_blank's
// for the stream to stop at a vertical blank: a frame at 10 Hz.
constexpr auto kOtgStopTimeout = std::chrono::milliseconds(100);
constexpr auto kStreamStopTimeout = std::chrono::milliseconds(102);
constexpr auto kClockOnTimeout = std::chrono::microseconds(1000);
constexpr auto kPowerDomainTimeout = std::chrono::microseconds(1000);

// The timing generator's disable point: at the end of the first line of the vertical blank.
constexpr uint32_t kDisablePointVblank = 3;
// The stream's disable point: at the start of the next vertical blank.
constexpr uint32_t kStreamDisableAtVblank = 2;
// enc1_stream_encoder_dp_unblank's N for the M/N video clock ratio.
constexpr uint32_t kVideoN = 0x8000;
// What set_dp_phy_pattern_passthrough_mode leaves.
constexpr uint32_t kIdleBsInterval = 0x2000;
constexpr uint32_t kScramblerBsCount = 0x1ff;

// What amdgpu's display core asked of the SMU for this panel on the laptop (Reference data in the
// README): one display, and the lowest data fabric and display controller clocks and deep sleep
// clock it reported, in MHz.
constexpr uint32_t kMinFabricClock = 400;
constexpr uint32_t kMinDcefClock = 300;
constexpr uint32_t kMinDeepSleepDcefClock = 9;

// DCN 1.0's display clock for a pixel clock, as amdgpu's display mode library sizes it for one
// unscaled pipe: 0.5% for the PHY's spread spectrum and 1% ramping margin. 138.65 MHz gave the 141
// MHz amdgpu set on the laptop.
uint32_t displayClockFor(uint32_t pixelClockKhz) {
  auto khz = uint64_t{pixelClockKhz} * 1005 * 101;
  return static_cast<uint32_t>((khz + 100000ull * 1000 - 1) / (100000ull * 1000));
}

// How long one of the panel's tables may wait on the hardware, such as for the PHY's PLL to lock,
// which takes well under a millisecond when it works: far less than amdgpu's 20 s, since link
// training calls them up to four times over and the driver does nothing else meanwhile.
constexpr auto kTableStuckLimit = std::chrono::milliseconds(2000);

// PGFSM_PWR_STATUS reads zero when the domain is on.
constexpr uint32_t kDomainOn = 0;
} // namespace

Panel::Panel(base::Executor &executor, const Mmio &mmio, VideoBios bios, PanelPath path)
    : executor_(executor), mmio_(mmio), bios_(std::move(bios)), path_(path), aux_(mmio, path.aux) {
  bios_.atom().setStuckLimit(kTableStuckLimit);
}

Register Panel::link(const Register &first) const {
  return at(first, path_.transmitter, kDigStride);
}

Register Panel::stream(const Register &first) const { return at(first, frontEnd_, kDigStride); }

Register Panel::hpd(const Register &first) const { return at(first, path_.hpd, kHpdStride); }

Register Panel::aux(const Register &first) const { return at(first, path_.aux, kAuxStride); }

std::unique_ptr<Panel> Panel::attach(base::Executor &executor, const Mmio &mmio, VideoBios bios,
                                     std::string &why) {
  auto path = bios.embeddedPanel(mmio, why);
  if (!path) {
    return nullptr;
  }

  // The command table versions the parameters below are laid out for.
  struct Needed {
    unsigned index;
    uint8_t format;
    uint8_t content;
    const char *name;
  };
  for (const auto &needed : {Needed{kTransmitterControl, 1, 6, "dig1transmittercontrol"},
                             Needed{kSetPixelClock, 1, 7, "setpixelclock"},
                             Needed{kEnableDispPowerGating, 2, 1, "enabledisppowergating"}}) {
    auto table = bios.atom().commandTable(needed.index);
    if (!table || (table->format != needed.format) || (table->content != needed.content)) {
      char text[128];
      snprintf(text, sizeof(text), "the video BIOS's %s is not version %u.%u", needed.name,
               needed.format, needed.content);
      why = text;
      return nullptr;
    }
  }

  std::unique_ptr<Panel> panel(new Panel(executor, mmio, std::move(bios), *path));
  auto &self = *panel;

  // How firmware drives the panel: its DIG enabled, fed by one front end, which takes the first
  // timing generator, whose pixel clock is a DP DTO.
  auto backEnd = mmio.read(self.link(kDigBeCntl));
  auto frontEnds = (backEnd & kDigFeSourceSelect) >> kDigFeSourceSelectShift;
  if (!(mmio.read(self.link(kDigBeEnCntl)) & kDigEnable) || (std::popcount(frontEnds) != 1)) {
    why = "firmware did not leave the panel's DIG enabled with one front end";
    return nullptr;
  }
  self.frontEnd_ = static_cast<unsigned>(std::countr_zero(frontEnds));
  if ((mmio.read(self.stream(kDigFeCntl)) & kDigSourceSelect) != 0) {
    why = "the panel's stream is not on the first timing generator";
    return nullptr;
  }
  if (!(mmio.read(kOtg0PixelRateCntl) & kDpDto0Enable)) {
    why = "the first timing generator's pixel clock is not a DP DTO";
    return nullptr;
  }
  // The DTO's modulo is the DP reference clock in Hz, which the video BIOS's agreement with amdgpu
  // makes its phase the pixel clock in Hz.
  auto phase = mmio.read(kDpDto0Phase);
  auto modulo = mmio.read(kDpDto0Modulo);
  self.pixelClockKhz_ = phase / 1000;
  self.dprefclkMhz_ = (modulo + 999999) / 1000000;
  self.displayClockMhz_ = displayClockFor(self.pixelClockKhz_);
  self.dentist_ = mmio.read(kDentistDispclkCntl);

  // What the sink offers and what firmware trained it to.
  uint8_t set[2] = {};
  uint8_t downspread = 0;
  uint8_t edpRevision = 0;
  if (!self.readDpcd(kDpcdReceiverCapabilities, self.capabilities_, "its capabilities") ||
      !self.readDpcd(kDpcdLinkBwSet, set, "the link firmware set") ||
      !self.readDpcd(kDpcdDownspreadCtrl, std::span(&downspread, 1), "its downspread") ||
      !self.readDpcd(kDpcdEdpConfigurationSet, std::span(&self.link_.edpConfiguration, 1),
                     "its eDP configuration") ||
      !self.readDpcd(kDpcdEdpRevision, std::span(&edpRevision, 1), "its eDP revision")) {
    why = "the panel's DPCD could not be read";
    return nullptr;
  }
  self.edpRevision_ = edpRevision;
  self.link_.rate = set[0];
  self.link_.lanes = set[1] & kLaneCountMask;
  self.link_.enhancedFraming = set[1] & kEnhancedFraming;
  self.link_.downspread = downspread;
  const auto &caps = self.capabilities_;
  base::logInfo("Built-in panel: connector %04x on UNIPHY %c (encoder %04x), DIG front end %u, "
                "hot plug pin %u, AUX channel %u; video BIOS %s.",
                path->connector, 'A' + path->transmitter, path->encoder, self.frontEnd_,
                path->hpd + 1, path->aux, self.bios_.atom().partNumber().c_str());
  base::logInfo(
      "  DPCD %x.%x, eDP revision %x, at most %u lanes at %x (downspread %x, TPS3 %s, "
      "eDP configuration %02x, training interval %02x); firmware trained %u lanes at %x%s, "
      "downspread %02x, eDP configuration set %02x.",
      caps[0] >> 4, caps[0] & 0xf, edpRevision, caps[kMaxLaneCount] & kLaneCountMask, caps[1],
      caps[kMaxDownspread], (caps[kMaxLaneCount] & kTps3Supported) ? "yes" : "no",
      caps[kEdpConfigurationCap], caps[kTrainingAuxReadInterval], self.link_.lanes, self.link_.rate,
      self.link_.enhancedFraming ? " with enhanced framing" : "", downspread,
      self.link_.edpConfiguration);
  base::logInfo("  Pixel clock %u kHz from the DP DTO (DP reference %u MHz); display clock %u MHz; "
                "DENTIST_DISPCLK_CNTL %08x; source panel mode %08x.",
                self.pixelClockKhz_, self.dprefclkMhz_, self.displayClockMhz_, self.dentist_,
                mmio.read(self.link(kDpDphyInternalCtrl)));
  if (((self.link_.rate != 0x06) && (self.link_.rate != 0x0a) && (self.link_.rate != 0x14)) ||
      ((self.link_.lanes != 1) && (self.link_.lanes != 2) && (self.link_.lanes != 4))) {
    why = "firmware's link is not one this driver can train";
    return nullptr;
  }

  return panel;
}

bool Panel::atom(unsigned table, std::span<uint32_t> parameters, const char *what) {
  struct Bus final : AtomBus {
    const Mmio &mmio;
    explicit Bus(const Mmio &mmio) : mmio(mmio) {}
    uint32_t read(uint32_t index) override { return mmio.readIndex(index); }
    void write(uint32_t index, uint32_t value) override { mmio.writeIndex(index, value); }
    void delay(uint32_t microseconds) override { usleep(microseconds); }
  } bus(mmio_);

  base::logSync();
  std::string error;
  if (!bios_.atom().execute(bus, table, parameters, error)) {
    base::logError("The video BIOS's table for %s failed: %s.", what, error.c_str());
    return false;
  }
  if (!bios_.atom().anomaly().empty()) {
    base::logWarning("The video BIOS's table for %s: %s.", what, bios_.atom().anomaly().c_str());
  }
  return true;
}

bool Panel::transmitter(uint8_t action, uint8_t modeOrLaneSet, uint8_t lanes,
                        uint32_t symbolClock10Khz, const char *what) {
  // dig_transmitter_control_ps_allocation_v1_6: the parameters, then four reserved dwords. No front
  // end is named (dig_encoder_sel_to_atom gives 0 on DCN), since the driver connects it itself.
  uint32_t parameters[8] = {
      uint32_t{static_cast<uint8_t>(path_.transmitter)} | (uint32_t{action} << 8) |
          (uint32_t{modeOrLaneSet} << 16) | (uint32_t{lanes} << 24),
      symbolClock10Khz,
      uint32_t{static_cast<uint8_t>(path_.hpd + 1)} |
          (uint32_t{static_cast<uint8_t>(path_.connector)} << 16),
  };
  return atom(kTransmitterControl, parameters, what);
}

bool Panel::readDpcd(uint32_t address, std::span<uint8_t> into, const char *what) {
  if (aux_.read(address, into)) {
    return true;
  }
  base::logWarning("Reading the panel's DPCD at %x (%s) failed: %s.", address, what,
                   AuxChannel::describe(aux_.last()));
  return false;
}

bool Panel::writeDpcd(uint32_t address, std::span<const uint8_t> from, const char *what) {
  if (aux_.write(address, from)) {
    return true;
  }
  base::logWarning("Writing the panel's DPCD at %x (%s) failed: %s.", address, what,
                   AuxChannel::describe(aux_.last()));
  return false;
}

bool Panel::writeDpcd(uint32_t address, uint8_t value, const char *what) {
  return writeDpcd(address, std::span<const uint8_t>(&value, 1), what);
}

void Panel::save(std::span<const Register> group, std::vector<Saved> &into,
                 Register (Panel::*place)(const Register &) const) {
  into.clear();
  for (const auto &reg : group) {
    auto placed = place ? (this->*place)(reg) : reg;
    into.push_back({placed, mmio_.read(placed)});
  }
}

void Panel::restore(const std::vector<Saved> &saved) {
  for (const auto &entry : saved) {
    mmio_.write(entry.reg, entry.value);
  }
}

base::Async<bool> Panel::sleep(std::chrono::microseconds time) {
  if (time.count() > 0) {
    auto timer = base::Timer::create();
    timer.setAfter(std::chrono::microseconds(static_cast<uint64_t>(time.count())));
    (void)co_await base::Awaitable(executor_, timer.handle());
  }
  co_return true;
}

base::Async<bool> Panel::until(std::function<bool()> reached, std::chrono::microseconds limit,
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

// dce_is_panel_powered_on.
bool Panel::panelPowered() const {
  auto control = mmio_.read(kPwrseqCntl);
  return (mmio_.read(kPwrseqState) & kPwrseqTargetStateReached) ||
         ((control & kPanelDigon) && (control & kPanelDigonOverride));
}

void Panel::logState(const char *when) const {
  base::logInfo("The display engine %s: BIOS_SCRATCH_6 %08x, _7 %08x; panel power sequencer %08x "
                "(state %08x); DIG %08x (enable %08x); OTG %08x; HUBP %08x; DOMAIN0/1 %08x %08x "
                "(status %08x %08x); DENTIST %08x; hot plug %08x; D1VGA %08x; SMU responses %08x "
                "%08x; hub frame buffer base %08x.",
                when, mmio_.read(kBiosScratch6), mmio_.read(kBiosScratch7), mmio_.read(kPwrseqCntl),
                mmio_.read(kPwrseqState), mmio_.read(link(kDigBeCntl)),
                mmio_.read(link(kDigBeEnCntl)), mmio_.read(kOtg0Control), mmio_.read(kHubp0Cntl),
                mmio_.read(kDomain0PgConfig), mmio_.read(at(kDomain0PgConfig, 1, kDomainStride)),
                mmio_.read(kDomain0PgStatus), mmio_.read(at(kDomain0PgStatus, 1, kDomainStride)),
                mmio_.read(kDentistDispclkCntl), mmio_.read(hpd(kHpdIntStatus)),
                mmio_.read(kD1VgaControl), mmio_.read(kMp1C2pMsg90), mmio_.read(kMp1C2pMsg91),
                mmio_.read(kHubState[0]));
}

base::Async<bool> Panel::lightBacklight(bool lit) {
  if (lit) {
    // edp_receiver_ready_T7: from eDP 1.2 the sink says when it can show video.
    if (edpRevision_ >= kEdp12) {
      uint8_t status = 0;
      auto ready = co_await until(
          [this, &status] {
            return aux_.read(kDpcdSinkStatus, std::span(&status, 1)) &&
                   (status & kReceivePort0Ready);
          },
          kSinkReadyTimeout, std::chrono::microseconds(1000));
      if (!ready) {
        base::logWarning("The panel did not report itself ready for video (sink status %02x).",
                         status);
      }
    }
    transmitter(kActionBacklightOn, kDigModeDp, kAllLanes, 0, "switching the backlight on");
  } else {
    transmitter(kActionBacklightOff, kDigModeDp, kAllLanes, 0, "switching the backlight off");
  }
  co_return true;
}

// dce110_edp_power_control and dce110_edp_wait_for_hpd_ready.
base::Async<bool> Panel::powerPanel(bool on) {
  if (on == panelPowered()) {
    co_return true;
  }
  if (!on) {
    transmitter(kActionPowerOff, kDigModeUnnamed, kAllLanes, 0, "switching the panel's power off");
    poweredOff_ = std::chrono::steady_clock::now();
    co_return true;
  }

  if (poweredOff_) {
    auto off = std::chrono::steady_clock::now() - *poweredOff_;
    if (off < kPanelOffMinimum) {
      co_await sleep(std::chrono::duration_cast<std::chrono::microseconds>(kPanelOffMinimum - off));
    }
  }
  base::logInfo("Switching the panel's power on.");
  if (!transmitter(kActionPowerOn, kDigModeUnnamed, kAllLanes, 0,
                   "switching the panel's power on")) {
    co_return false;
  }
  auto started = std::chrono::steady_clock::now();
  auto present = co_await until([this] { return mmio_.read(hpd(kHpdIntStatus)) & kHpdSense; },
                                kHpdTimeout, kHpdPoll);
  auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - started)
                    .count();
  if (!present) {
    base::logWarning("The panel's hot plug detect did not rise within %lld ms of power on "
                     "(%08x).",
                     static_cast<long long>(waited), mmio_.read(hpd(kHpdIntStatus)));
  } else {
    base::logInfo("  Its hot plug detect rose %lld ms after power on.",
                  static_cast<long long>(waited));
  }
  co_return true;
}

// dcn10_link_encoder_set_dp_phy_pattern_training_pattern.
void Panel::setTrainingPattern(uint32_t pattern) {
  mmio_.write(link(kDpDphyTrainingPatternSel), pattern);
  mmio_.modify(link(kDpLinkCntl), kDpLinkTrainingComplete, 0);
  mmio_.modify(link(kDpDphyCntl), kDphyBypass, 0);
  mmio_.modify(link(kDpDphyPrbsCntl), kDphyPrbsEnable, 0);
}

// dcn10_link_encoder_dp_set_lane_settings: the video BIOS sets each lane's swing and
// pre-emphasis, all to the same values.
void Panel::setLaneSettings(uint8_t laneSet) {
  for (unsigned lane = 0; lane < link_.lanes; ++lane) {
    transmitter(kActionSetupVoltageSwing, laneSet, link_.lanes, link_.rate * kLinkRateUnitKhz / 10,
                "setting the link's voltage swing");
  }
}

// set_dp_phy_pattern_passthrough_mode: the link carries idle patterns and then video.
void Panel::videoIdle() {
  mmio_.modify(link(kDpLinkFramingCntl),
               kDpIdleBsInterval | kDpVbidDisable | kDpVidEnhancedFrameMode,
               kIdleBsInterval | kDpVidEnhancedFrameMode);
  mmio_.modify(link(kDpDphyScramCntl), kDphyScramblerBsCount,
               kScramblerBsCount << kDphyScramblerBsCountShift);
  mmio_.modify(link(kDpLinkCntl), 0, kDpLinkTrainingComplete);
  mmio_.modify(link(kDpDphyCntl), kDphyBypass, 0);
  mmio_.modify(link(kDpDphyPrbsCntl), kDphyPrbsEnable, 0);
}

// One attempt of perform_link_training_with_retries: dp_enable_link_phy, then
// dc_link_dp_perform_link_training with dp_perform_8b_10b_link_training's clock recovery and
// channel equalization, as decide_8b_10b_training_settings sets them up for a sink without
// repeaters.
base::Async<bool> Panel::trainOnce() {
  const auto lanes = link_.lanes;
  const auto symbolClock10Khz = link_.rate * kLinkRateUnitKhz / 10;

  // enc1_configure_encoder, then the PHY started at the link's rate.
  mmio_.write(link(kDpConfig), lanes - 1u);
  mmio_.modify(link(kDpDphyScramCntl), 0, kDphyScramblerAdvance);
  base::logInfo("Starting UNIPHY %c: %u lanes at %x.", 'A' + path_.transmitter, lanes, link_.rate);
  if (!transmitter(kActionEnable, kDigModeDp, lanes, symbolClock10Khz, "starting the PHY")) {
    co_return false;
  }
  writeDpcd(kDpcdSetPower, kPowerD0, "waking the sink");
  co_await sleep(std::chrono::microseconds(1000));

  // dp_set_panel_mode, with the source's half as dce110's setup_panel_mode writes it: eDP's
  // alternate scrambler reset, when the panel can. amdgpu asks the PSP's display topology
  // application for the source's half on DCN 1.0; firmware leaves it on at boot, and losing power
  // clears it. The panel's half follows whatever the source's reads back, since a mismatch
  // scrambles the video into colored noise.
  if (capabilities_[kEdpConfigurationCap] & kAlternateScramblerReset) {
    auto was = mmio_.read(link(kDpDphyInternalCtrl));
    mmio_.write(link(kDpDphyInternalCtrl), kDphyPanelModeEdp);
    auto source = mmio_.read(link(kDpDphyInternalCtrl));
    uint8_t configuration = 0;
    if (readDpcd(kDpcdEdpConfigurationSet, std::span(&configuration, 1), "its eDP configuration")) {
      auto wanted = static_cast<uint8_t>((source & kDphyPanelModeEdp)
                                             ? (configuration | kAlternateScramblerReset)
                                             : (configuration & ~kAlternateScramblerReset));
      if (wanted != configuration) {
        writeDpcd(kDpcdEdpConfigurationSet, wanted, "its eDP panel mode");
      }
      if (!assrReported_) {
        assrReported_ = true;
        base::logInfo("Alternate scrambler reset: source %08x, %08x after writing it; panel %02x, "
                      "now %02x.",
                      was, source, configuration, wanted);
      }
    }
  }

  writeDpcd(kDpcdTrainingPatternSet, 0, "leaving training");
  (void)aux_.write(kDpcdChannelCodingSet,
                   std::span<const uint8_t>(&kChannelCoding8b10b, 1)); // Only DP 1.4 sinks take it.
  writeDpcd(kDpcdDownspreadCtrl, link_.downspread, "the downspread");
  writeDpcd(kDpcdLaneCountSet,
            static_cast<uint8_t>(lanes | (link_.enhancedFraming ? kEnhancedFraming : 0)),
            "the lane count");
  writeDpcd(kDpcdLinkBwSet, link_.rate, "the link rate");

  // TRAINING_AUX_RD_INTERVAL counts in 4 ms from DPCD 1.2; zero, or an older sink, means the
  // defaults.
  auto interval = capabilities_[kTrainingAuxReadInterval] & 0x7f;
  auto useInterval = (capabilities_[0] >= 0x12) && interval;
  auto crWait = std::chrono::microseconds(useInterval ? interval * 4000 : 100);
  auto eqWait = std::chrono::microseconds(useInterval ? interval * 4000 : 400);
  auto eqPattern = (capabilities_[kMaxLaneCount] & kTps3Supported) ? kPattern3 : kPattern2;

  uint8_t swing = 0;
  uint8_t emphasis = 0;
  auto laneSet = [&] {
    return static_cast<uint8_t>(swing | ((swing == kMaxLevel) ? kMaxSwingReached : 0) |
                                (emphasis << kPreEmphasisShift) |
                                ((emphasis == kMaxLevel) ? kMaxPreEmphasisReached : 0));
  };
  // Writes the pattern and every lane's setting in one burst the first time, then the settings.
  auto writeSettings = [&](bool first, uint32_t pattern) {
    uint8_t burst[5] = {static_cast<uint8_t>(kScramblingDisable | (pattern + 1))};
    for (unsigned lane = 0; lane < lanes; ++lane) {
      burst[1 + lane] = laneSet();
    }
    return first ? writeDpcd(kDpcdTrainingPatternSet, std::span<const uint8_t>(burst, 1 + lanes),
                             "a training pattern")
                 : writeDpcd(kDpcdTrainingLane0Set, std::span<const uint8_t>(burst + 1, lanes),
                             "the lanes' settings");
  };
  uint8_t status[6] = {};
  auto laneStatus = [&](unsigned lane) { return (status[lane / 2] >> (4 * (lane % 2))) & 0xf; };
  auto all = [&](uint8_t bits) {
    for (unsigned lane = 0; lane < lanes; ++lane) {
      if ((laneStatus(lane) & bits) != bits) {
        return false;
      }
    }
    return true;
  };
  // dp_decide_lane_settings with maximize_lane_settings: the highest request of any lane, for all.
  auto adjust = [&] {
    uint8_t wantSwing = 0;
    uint8_t wantEmphasis = 0;
    for (unsigned lane = 0; lane < lanes; ++lane) {
      auto request = (status[4 + lane / 2] >> (4 * (lane % 2))) & 0xf;
      wantSwing = std::max<uint8_t>(wantSwing, request & 0x3);
      wantEmphasis = std::max<uint8_t>(wantEmphasis, (request >> 2) & 0x3);
    }
    swing = std::min(wantSwing, kMaxLevel);
    emphasis = std::min<uint8_t>(wantEmphasis, kMaxLevel - swing);
  };
  auto readStatus = [&] { return readDpcd(kDpcdLaneStatus, status, "the lanes' status"); };

  // Clock recovery.
  setTrainingPattern(kPattern1);
  bool recovered = false;
  unsigned sameSwing = 0;
  for (unsigned tries = 0; tries < kMaxClockRecoveryTries; ++tries) {
    setLaneSettings(static_cast<uint8_t>(swing | (emphasis << kPreEmphasisShift)));
    writeSettings(tries == 0, kPattern1);
    co_await sleep(crWait);
    if (!readStatus()) {
      break;
    }
    if (all(kCrDone)) {
      recovered = true;
      break;
    }
    if (swing == kMaxLevel) {
      break;
    }
    auto previous = swing;
    adjust();
    sameSwing = (swing == previous) ? sameSwing + 1 : 0;
    if (sameSwing >= kMaxSameSwingTries) {
      break;
    }
  }

  // Channel equalization.
  bool equalized = false;
  if (recovered) {
    setTrainingPattern(eqPattern);
    for (unsigned tries = 0; tries < kMaxEqualizationTries; ++tries) {
      setLaneSettings(static_cast<uint8_t>(swing | (emphasis << kPreEmphasisShift)));
      writeSettings(tries == 0, eqPattern);
      co_await sleep(eqWait);
      if (!readStatus() || !all(kCrDone)) {
        break;
      }
      if (all(kChannelEqDone | kSymbolLocked) && (status[2] & kInterlaneAlignDone)) {
        equalized = true;
        break;
      }
      adjust();
    }
  }

  // dpcd_exit_training_mode, then dp_transition_to_video_idle.
  writeDpcd(kDpcdTrainingPatternSet, 0, "leaving training");
  if (!equalized) {
    base::logWarning("Link training %s: lane status %02x %02x, alignment %02x, sink %02x, "
                     "requests %02x %02x, at swing %u and pre-emphasis %u.",
                     recovered ? "did not equalize the channel" : "did not recover the clock",
                     status[0], status[1], status[2], status[3], status[4], status[5], swing,
                     emphasis);
    co_return false;
  }
  videoIdle();
  base::logInfo("The link trained: %u lanes at %x, swing %u, pre-emphasis %u.", lanes, link_.rate,
                swing, emphasis);
  co_return true;
}

// perform_link_training_with_retries, without falling back to a slower link: the panel trained at
// firmware's settings once.
base::Async<bool> Panel::trainLink() {
  assrReported_ = false;
  for (unsigned attempt = 1; attempt <= kTrainingAttempts; ++attempt) {
    if (co_await trainOnce()) {
      co_return true;
    }
    // dp_disable_link_phy, then a longer wait each time.
    writeDpcd(kDpcdSetPower, kPowerD3, "powering the sink down");
    transmitter(kActionDisable, kDigModeDp, 0, 0, "stopping the PHY");
    mmio_.write(link(kDpDphyTrainingPatternSel), 0);
    mmio_.modify(link(kDpLinkCntl), kDpLinkTrainingComplete, 0);
    co_await sleep(
        std::chrono::duration_cast<std::chrono::microseconds>(kTrainingRetryDelay * attempt));
  }
  base::logError("The panel's link did not train in %u attempts.", kTrainingAttempts);
  co_return false;
}

base::Async<bool> Panel::powerDown() {
  // Everything powerUp writes back, as it is now.
  save(kClockState, clocks_);
  save(kHubState, hub_);
  save(kTimingState, timing_);
  save(kStreamState, stream_, &Panel::stream);
  save(kPlaneState, plane_);
  std::vector<Saved> hpdState;
  save(kHpdState, hpdState, &Panel::hpd);
  save(kAuxState, linkState_, &Panel::aux);
  linkState_.insert(linkState_.end(), hpdState.begin(), hpdState.end());
  otgControl_ = mmio_.read(kOtg0Control);
  vtgControl_ = mmio_.read(kVtg0Control);
  frontEndControl_ = mmio_.read(stream(kDigFeCntl));
  dentist_ = mmio_.read(kDentistDispclkCntl);
  saved_ = true;
  logState("before switching the panel off");

  // core_link_disable_stream for eDP: the backlight off, then the stream, from the next vertical
  // blank (enc1_stream_encoder_dp_blank), then the sink idle.
  co_await lightBacklight(false);
  if (mmio_.read(stream(kDpVidStreamCntl)) & kDpVidStreamEnable) {
    mmio_.modify(stream(kDpVidStreamCntl), kDpVidStreamDisDefer,
                 kStreamDisableAtVblank << kDpVidStreamDisDeferShift);
    mmio_.modify(stream(kDpVidStreamCntl), kDpVidStreamEnable, 0);
    if (!co_await until(
            [this] { return !(mmio_.read(stream(kDpVidStreamCntl)) & kDpVidStreamStatus); },
            kStreamStopTimeout, std::chrono::microseconds(1000))) {
      base::logWarning("The panel's stream did not stop at a vertical blank.");
    }
    mmio_.modify(stream(kDpSteerFifo), 0, kDpSteerFifoReset);
  }
  if (edpRevision_ >= kEdp12) {
    uint8_t status = 1;
    (void)co_await until(
        [this, &status] { return !aux_.read(kDpcdSinkStatus, std::span(&status, 1)) || !status; },
        kSinkIdleTimeout, std::chrono::microseconds(100));
  }

  // dp_disable_link_phy and disable_link_output: the sink to D3, the PHY off and its encoder reset,
  // the stream's front end disconnected, then the panel's power.
  writeDpcd(kDpcdSetPower, kPowerD3, "powering the sink down");
  transmitter(kActionDisable, kDigModeDp, 0, 0, "stopping the PHY");
  mmio_.write(link(kDpDphyTrainingPatternSel), 0);
  mmio_.modify(link(kDpLinkCntl), kDpLinkTrainingComplete, 0);
  mmio_.modify(link(kDigBeCntl), (1u << frontEnd_) << kDigFeSourceSelectShift, 0);
  co_await powerPanel(false);

  // optc1_disable_crtc.
  mmio_.modify(kOtg0Control, kOtgDisablePointCntl | kOtgMasterEnable,
               kDisablePointVblank << kOtgDisablePointCntlShift);
  mmio_.modify(kVtg0Control, kVtg0Enable, 0);
  if (!co_await until([this] { return !(mmio_.read(kOtg0ClockControl) & kOtgBusy); },
                      kOtgStopTimeout, std::chrono::microseconds(1000))) {
    base::logWarning("The timing generator did not stop.");
  }
  logState("with the panel off");
  co_return true;
}

bool Panel::initializeChip(bool always) {
  auto initialized = (mmio_.read(kBiosScratch7) & kBiosAsicInitComplete) != 0;
  if (initialized && !always) {
    return true;
  }
  uint32_t parameters[16] = {bios_.bootupEngineClock(), bios_.bootupMemoryClock()};
  base::logInfo("%s; running its asic_init.", initialized
                                                  ? "The video BIOS says the chip is initialized"
                                                  : "The video BIOS says the chip is not "
                                                    "initialized");
  base::logSync();
  return atom(kAsicInit, parameters, "initializing the chip");
}

base::Async<bool> Panel::powerUp() {
  if (!saved_) {
    base::logError("Not lighting the panel: nothing was recorded before it went off.");
    co_return false;
  }
  logState("before lighting the panel");

  if (!initializeChip()) {
    co_return false;
  }

  // dcn10_disable_vga.
  if ((mmio_.read(kD1VgaControl) | mmio_.read(kD2VgaControl) | mmio_.read(kD3VgaControl) |
       mmio_.read(kD4VgaControl)) &
      kD1VgaModeEnable) {
    base::logInfo("The display is in VGA mode; leaving it.");
    for (const auto *reg : {&kD1VgaControl, &kD2VgaControl, &kD3VgaControl, &kD4VgaControl}) {
      mmio_.write(*reg, 0);
    }
    mmio_.modify(kVgaTestControl, 0, kVgaTestEnable);
    mmio_.modify(kVgaTestControl, 0, kVgaTestRenderStart);
  }

  // dcn10_bios_golden_init: the whole engine, then each pipe disabled.
  uint32_t gating[4] = {uint32_t{kPipeInit} << 8};
  if (!atom(kEnableDispPowerGating, gating, "the display engine's golden settings")) {
    co_return false;
  }
  for (unsigned pipe = 0; pipe < kPipes; ++pipe) {
    uint32_t parameters[4] = {pipe | (uint32_t{kPipeDisable} << 8)};
    if (!atom(kEnableDispPowerGating, parameters, "disabling a pipe")) {
      co_return false;
    }
  }

  // rv1_update_clocks: the SMU told a display is up and what it needs, the display clock set, and
  // the DP reference clock if waking left the divider firmware chose changed.
  {
    Smu smu(mmio_);
    auto report = [](const char *what, const Smu::Answer &answer) {
      if (!answer.ok()) {
        base::logWarning("The SMU answered %s with %s (%x).", what, Smu::describe(answer.response),
                         answer.response);
      }
    };
    report("SetDisplayCount", smu.send(smu10::kSetDisplayCount, 1));
    report("SetHardMinFclkByFreq", smu.send(smu10::kSetHardMinFclkByFreq, kMinFabricClock));
    report("SetHardMinDcefclkByFreq", smu.send(smu10::kSetHardMinDcefclkByFreq, kMinDcefClock));
    report("SetMinDeepSleepDcefclk",
           smu.send(smu10::kSetMinDeepSleepDcefclk, kMinDeepSleepDcefClock));
    auto display = smu.sendDisplay(smu10::kSetDispclkFreq, displayClockMhz_);
    report("SetDispclkFreq", display);
    constexpr uint32_t kDprefclkDivider = 0x7f000000;
    auto dentist = mmio_.read(kDentistDispclkCntl);
    if ((dentist & kDprefclkDivider) != (dentist_ & kDprefclkDivider)) {
      base::logInfo("The DP reference clock's divider changed (%08x, was %08x); setting it to %u "
                    "MHz.",
                    dentist, dentist_, dprefclkMhz_);
      report("SetDprefclkFreq", smu.sendDisplay(smu10::kSetDprefclkFreq, dprefclkMhz_));
    }
    base::logInfo("Display clock %u MHz (asked %u); DENTIST_DISPCLK_CNTL %08x, was %08x.",
                  display.value, displayClockMhz_, mmio_.read(kDentistDispclkCntl), dentist_);
  }
  restore(clocks_);

  // dcn10_link_encoder_hw_init: the PHY's initialization, the AUX channel's hot plug pin and
  // receive window (dcn10_aux_initialize), and the DIG's hot plug pin (hpd_initialize).
  if (!transmitter(kActionInit, kDigModeDp, kAllLanes, 0, "initializing the PHY")) {
    co_return false;
  }
  mmio_.modify(aux(kAuxControl), kAuxHpdSelect | kAuxLsReadEnable, path_.hpd << kAuxHpdSelectShift);
  mmio_.modify(aux(kAuxDphyRxControl0), kAuxRxReceiveWindow, 0);
  restore(linkState_);
  mmio_.modify(link(kDigBeCntl), kDigHpdSelect, path_.hpd << kDigHpdSelectShift);

  // dcn10_enable_power_gating_plane, then power_on_plane for the first pipe: its DPP (domain 1)
  // and DCHUBP (domain 0) on.
  for (unsigned domain = 0; domain < 2 * kPipes; ++domain) {
    mmio_.modify(at(kDomain0PgConfig, domain, kDomainStride), kDomainPowerForceOn, 0);
  }
  mmio_.write(kDcIpRequestCntl, kIpRequestEnable);
  for (unsigned domain : {1u, 0u}) {
    mmio_.modify(at(kDomain0PgConfig, domain, kDomainStride), kDomainPowerGate, 0);
    auto status = at(kDomain0PgStatus, domain, kDomainStride);
    if (!co_await until(
            [this, status] { return (mmio_.read(status) & kDomainPgfsmPwrStatus) == kDomainOn; },
            kPowerDomainTimeout, std::chrono::microseconds(10))) {
      base::logWarning("Display power domain %u did not come on (%08x).", domain,
                       mmio_.read(status));
    }
  }
  mmio_.write(kDcIpRequestCntl, 0);

  // The hub's watermarks, taken at once (hubbub1_wm_change_req_wa).
  restore(hub_);
  mmio_.modify(kDchubbubWatermarkChangeCntl, kWatermarkChangeRequest, 0);
  mmio_.modify(kDchubbubWatermarkChangeCntl, 0, kWatermarkChangeRequest);

  // dcn10_enable_stream_timing: the timing generator's clocks, the pixel clock, the timing, and the
  // generator started showing black.
  mmio_.modify(kOdm0InputClockControl, 0, kOptcInputClockEnable | kOptcInputClockGateDisable);
  mmio_.modify(kOtg0ClockControl, 0, kOtgClockEnable | kOtgClockGateDisable);
  if (!co_await until(
          [this] {
            return (mmio_.read(kOdm0InputClockControl) & kOptcInputClockOn) &&
                   (mmio_.read(kOtg0ClockControl) & kOtgClockOn);
          },
          kClockOnTimeout, std::chrono::microseconds(10))) {
    base::logWarning("The timing generator's clocks did not come on (%08x %08x).",
                     mmio_.read(kOdm0InputClockControl), mmio_.read(kOtg0ClockControl));
  }
  uint32_t pixelClock[4] = {pixelClockKhz_ * 10,
                            uint32_t{kPllDpDto} | (uint32_t{path_.encoder & 0xffu} << 8) |
                                (uint32_t{kEncoderModeDp} << 16),
                            0};
  if (!atom(kSetPixelClock, pixelClock, "the pixel clock")) {
    co_return false;
  }
  restore(timing_);
  mmio_.write(kOtg0Control, otgControl_ & ~kOtgMasterEnable);
  mmio_.write(kVtg0Control, vtgControl_ & ~kVtg0Enable);
  mmio_.modify(kOtg0BlankControl, kOtgBlankDataEnable | kOtgBlankDeMode, kOtgBlankDataEnable);
  mmio_.modify(kVtg0Control, 0, kVtg0Enable);
  mmio_.modify(kOtg0Control, kOtgDisablePointCntl | kOtgMasterEnable,
               (kDisablePointVblank << kOtgDisablePointCntlShift) | kOtgMasterEnable);

  // core_link_enable_stream: the front end on the timing generator, the stream's attributes, the
  // DIG in DP mode, then the link. The transmitter's enable table rewrites DIG_BE_CNTL, so as
  // dce110_enable_stream does, the back end is connected to the front end (and its hot plug pin
  // chosen again) once the link is up.
  mmio_.write(stream(kDigFeCntl), frontEndControl_ & ~kDigStart);
  restore(stream_);
  mmio_.modify(link(kDigBeCntl), kDigMode, 0);
  if (!co_await powerPanel(true)) {
    co_return false;
  }
  if (!co_await trainLink()) {
    co_return false;
  }
  auto trained = mmio_.read(link(kDigBeCntl));
  mmio_.modify(link(kDigBeCntl), kDigMode | kDigFeSourceSelect | kDigHpdSelect,
               ((1u << frontEnd_) << kDigFeSourceSelectShift) | (path_.hpd << kDigHpdSelectShift));
  base::logInfo("DIG_BE_CNTL %08x after training, %08x with the front end connected.", trained,
                mmio_.read(link(kDigBeCntl)));

  // enc1_stream_encoder_dp_unblank: the M/N ratio started at its nominal value and then measured,
  // the FIFO resynchronized, and the stream on from the next frame.
  auto linkKhz = uint64_t{link_.rate} * kLinkRateUnitKhz;
  auto videoM = static_cast<uint32_t>(uint64_t{kVideoN} * pixelClockKhz_ / linkKhz);
  mmio_.modify(stream(kDpVidTiming), kDpVidMnGenEnable, 0);
  mmio_.write(stream(kDpVidN), kVideoN);
  mmio_.write(stream(kDpVidM), videoM);
  mmio_.modify(stream(kDpVidTiming), kDpVidMnGenEnable | kDpVidNMul, kDpVidMnGenEnable);
  mmio_.modify(stream(kDigFeCntl), 0, kDigStart);
  mmio_.modify(stream(kDpSteerFifo), kDpSteerFifoReset, 0);
  usleep(100);
  mmio_.modify(stream(kDpVidStreamCntl), 0, kDpVidStreamEnable);

  // The first pipe's fetch, blending and color, under the timing generator's update lock as
  // dcn10_program_pipe writes them, with the pipe blanked: the caller programs the surface and
  // unblanks.
  mmio_.write(kOtg0GlobalControl0, 0);
  mmio_.write(kOtg0MasterUpdateLock, kOtgUpdateLock);
  restore(plane_);
  mmio_.modify(kHubp0Cntl, kHubpBlankEnable | kHubpTtuDisable, kHubpBlankEnable | kHubpTtuDisable);
  mmio_.write(kOtg0MasterUpdateLock, 0);

  // The display is a driver's again (bios_set_scratch_acc_mode_change).
  mmio_.modify(kBiosScratch6, 0, kBiosAcceleratedMode);
  logState("with the panel lit");
  co_return true;
}
} // namespace desktop::amdgpu
