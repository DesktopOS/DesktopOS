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
#include "modeset.h"
#include "smu.h"

#include <algorithm>
#include <base/commandline.h>
#include <base/log.h>
#include <base/timer.h>
#include <bit>
#include <cstdio>
#include <display/edid.h>
#include <unistd.h>

namespace desktop::amdgpu {
namespace {

// What amdgpu passes as the lane count for actions that are not about the link.
constexpr uint8_t kAllLanes = 4;

// enable_disp_power_gating's actions (ATOM_DISABLE, ATOM_INIT), and the pipes it initializes.
constexpr uint8_t kPipeDisable = 0;
constexpr uint8_t kPipeInit = 7;
constexpr unsigned kPipes = 4;

// The DPCD (drm_dp.h), and the receiver capability field's bytes the panel is described by.
constexpr uint32_t kDpcdReceiverCapabilities = dp::dpcd::kReceiverCapabilities;
constexpr size_t kMaxLinkRate = 1;
constexpr size_t kMaxLaneCount = 2;
constexpr size_t kMaxDownspread = 3;
constexpr size_t kEdpConfigurationCap = 0x0d;
constexpr size_t kTrainingAuxReadInterval = 0x0e;
constexpr uint32_t kDpcdLinkBwSet = dp::dpcd::kLinkBwSet;
constexpr uint32_t kDpcdDownspreadCtrl = dp::dpcd::kDownspreadCtrl;
constexpr uint32_t kDpcdEdpConfigurationSet = dp::dpcd::kEdpConfigurationSet;
constexpr uint32_t kDpcdSinkStatus = dp::dpcd::kSinkStatus;
constexpr uint32_t kDpcdEdpRevision = dp::dpcd::kEdpRevision;
constexpr uint8_t kEnhancedFraming = 0x80;
constexpr uint8_t kLaneCountMask = 0x1f;
constexpr uint8_t kTps3Supported = 0x40;
constexpr uint8_t kEdp12 = 1;
constexpr uint8_t kReceivePort0Ready = 0x01;

// dc_link_dp.c's attempts at the whole training.
constexpr unsigned kTrainingAttempts = 4;

// eDP's power sequencing, as dce110_edp_power_control and dce110_edp_wait_for_hpd_ready keep it: at
// least 500 ms off (T12), and up to 300 ms for hot plug detect to rise after power on.
constexpr auto kPanelOffMinimum = std::chrono::milliseconds(500);
constexpr auto kHpdTimeout = std::chrono::milliseconds(300);
constexpr auto kHpdPoll = std::chrono::milliseconds(10);
// edp_receiver_ready_T7 and _T9.
constexpr auto kSinkReadyTimeout = std::chrono::milliseconds(50);
constexpr auto kSinkIdleTimeout = std::chrono::microseconds(5000);

// optc1_disable_crtc's wait for the timing generator to stop.
constexpr auto kOtgStopTimeout = std::chrono::milliseconds(100);
constexpr auto kPowerDomainTimeout = std::chrono::microseconds(1000);

// The timing generator's disable point: at the end of the first line of the vertical blank.
constexpr uint32_t kDisablePointVblank = 3;

// PGFSM_PWR_STATUS reads zero when the domain is on.
constexpr uint32_t kDomainOn = 0;

// The connect filter amdgpu's link encoder sets on a hot plug pin (as Connectors sets it).
constexpr uint32_t kHpdToggleFilterCount = 0x00000008;
// The deep sleep DTO's modulo, which firmware sets to the DP reference clock in Hz as amdgpu does,
// whatever it lit; and amdgpu's DP reference clock on DCN 1.0, in case neither DTO has it.
constexpr Register kDccgDsDtoModulo{Block::kDce, 1, 0x0054, "DCCG_DS_DTO_MODULO"};
constexpr uint32_t kDefaultDpReferenceHz = 600'000'000;

} // namespace

Panel::Panel(base::Executor &executor, const Mmio &mmio, VideoBios &bios, DisplayPath path)
    : mmio_(mmio), bios_(bios), path_(path), dp_(executor, mmio, bios, path, "the panel") {}

Register Panel::link(const Register &first) const {
  return at(first, path_.transmitter, kDigStride);
}

Register Panel::stream(const Register &first) const { return at(first, frontEnd_, kDigStride); }

Register Panel::hpd(const Register &first) const { return at(first, path_.hpd, kHpdStride); }

Register Panel::aux(const Register &first) const { return at(first, path_.aux, kAuxStride); }

std::unique_ptr<Panel> Panel::attach(base::Executor &executor, const Mmio &mmio, VideoBios &bios,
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
  for (const auto &needed : {Needed{atom::kTransmitterControl, 1, 6, "dig1transmittercontrol"},
                             Needed{atom::kSetPixelClock, 1, 7, "setpixelclock"},
                             Needed{atom::kEnableDispPowerGating, 2, 1, "enabledisppowergating"}}) {
    auto table = bios.atom().commandTable(needed.index);
    if (!table || (table->format != needed.format) || (table->content != needed.content)) {
      char text[128];
      snprintf(text, sizeof(text), "the video BIOS's %s is not version %u.%u", needed.name,
               needed.format, needed.content);
      why = text;
      return nullptr;
    }
  }

  std::unique_ptr<Panel> panel(new Panel(executor, mmio, bios, *path));
  auto &self = *panel;

  // A panel firmware left dark, which a Pipe lights once wake() has read it.
  auto backEnd = mmio.read(self.link(kDigBeCntl));
  if (!(mmio.read(self.link(kDigBeEnCntl)) & kDigEnable)) {
    self.dark_ = true;
    base::logInfo("Built-in panel: connector %04x on UNIPHY %c (encoder %04x), hot plug pin %u, "
                  "AUX channel %u; video BIOS %s. Firmware left it dark: DIG %08x, panel power "
                  "sequencer %08x (state %08x), hot plug %08x (control %08x).",
                  path->connector, 'A' + path->transmitter, path->encoder, path->hpd + 1, path->aux,
                  self.bios_.atom().partNumber().c_str(), backEnd, mmio.read(kPwrseqCntl),
                  mmio.read(kPwrseqState), mmio.read(self.hpd(kHpdIntStatus)),
                  mmio.read(self.hpd(kHpdControl)));
    return panel;
  }

  // How firmware drives the panel: its DIG enabled, fed by one front end, which takes the first
  // timing generator, whose pixel clock is a DP DTO.
  auto frontEnds = (backEnd & kDigFeSourceSelect) >> kDigFeSourceSelectShift;
  if (std::popcount(frontEnds) != 1) {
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
  self.dpReferenceHz_ = modulo;
  self.dprefclkMhz_ = (modulo + 999999) / 1000000;
  self.displayClockMhz_ = displayClockFor(self.pixelClockKhz_);
  self.dentist_ = mmio.read(kDentistDispclkCntl);
  // Firmware's mode, as the first timing generator holds it, which waking lights the panel in.
  TimingRegisters registers;
  registers.horizontalTotal = mmio.read(kOtg0HTotal);
  registers.horizontalSync = mmio.read(kOtg0HSyncA);
  registers.horizontalBlank = mmio.read(kOtg0HBlankStartEnd);
  registers.horizontalSyncNegative = mmio.read(kOtg0HSyncACntl);
  registers.verticalTotal = mmio.read(kOtg0VTotal);
  registers.verticalSync = mmio.read(kOtg0VSyncA);
  registers.verticalBlank = mmio.read(kOtg0VBlankStartEnd);
  registers.verticalSyncNegative = mmio.read(kOtg0VSyncACntl);
  self.mode_ = timingOf(registers, self.pixelClockKhz_);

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
  if (!dp::trainable({self.link_.rate, self.link_.lanes})) {
    why = "firmware's link is not one this driver can train";
    return nullptr;
  }

  // What the panel says of itself, which names it and gives its size; without it the panel is
  // still driven, as the built-in display with no EDID.
  self.edid_ = self.readEdid();
  if (auto edid = display::parseEdid(self.edid_)) {
    base::logInfo("  EDID: %s (%s), %ux%u mm, %zu bytes.",
                  edid->name.empty() ? "no name" : edid->name.c_str(), edid->identity().c_str(),
                  edid->widthMillimeters, edid->heightMillimeters, self.edid_.size());
  } else {
    base::logWarning("The panel's EDID could not be read over AUX (%s); it is described without "
                     "one.",
                     AuxChannel::describe(self.dp_.aux().last()));
    self.edid_.clear();
  }
  return panel;
}

// Over I2C on the AUX channel at 0x50: the base block, then the first extension where the base
// block says there is one.
std::vector<uint8_t> Panel::readEdid() {
  constexpr uint8_t kEdidAddress = 0x50;
  constexpr size_t kBlock = 128;
  std::vector<uint8_t> edid(kBlock);
  if (!dp_.aux().readI2c(kEdidAddress, 0, edid)) {
    return {};
  }
  if (edid[126]) {
    edid.resize(2 * kBlock);
    if (!dp_.aux().readI2c(kEdidAddress, kBlock, std::span(edid).subspan(kBlock))) {
      edid.resize(kBlock);
    }
  }
  return edid;
}

base::Async<bool> Panel::wake() {
  logState("before waking the dark panel");
  base::logInfo(
      "  The panel's AUX channel %08x (PHY %08x %08x), hot plug control %08x (filter %08x); "
      "DP DTO %08x over %08x, deep sleep DTO modulo %08x.",
      mmio_.read(aux(kAuxControl)), mmio_.read(aux(kAuxState[0])), mmio_.read(aux(kAuxState[1])),
      mmio_.read(hpd(kHpdControl)), mmio_.read(hpd(kHpdToggleFilter)), mmio_.read(kDpDto0Phase),
      mmio_.read(kDpDto0Modulo), mmio_.read(kDccgDsDtoModulo));

  // dcn10_link_encoder_hw_init, as restoreEngine runs it, with the hot plug pin switched on as
  // amdgpu's link encoder enables it.
  if (!transmitter(atom::kActionInit, atom::kModeDp, kAllLanes, 0, "initializing the PHY")) {
    co_return false;
  }
  mmio_.modify(aux(kAuxControl), kAuxHpdSelect | kAuxLsReadEnable, path_.hpd << kAuxHpdSelectShift);
  mmio_.modify(aux(kAuxDphyRxControl0), kAuxRxReceiveWindow, 0);
  if (!(mmio_.read(hpd(kHpdControl)) & kHpdEnable)) {
    base::logInfo("The panel's hot plug pin %u was off; switching it on.", path_.hpd + 1);
    mmio_.modify(hpd(kHpdControl), 0, kHpdEnable);
  }
  mmio_.write(hpd(kHpdToggleFilter), kHpdToggleFilterCount);
  mmio_.modify(link(kDigBeCntl), kDigHpdSelect, path_.hpd << kDigHpdSelectShift);
  if (!co_await powerPanel(true)) {
    co_return false;
  }

  // What the sink offers, and what it says of itself.
  const char *why = nullptr;
  uint8_t edpRevision = 0;
  if (!readDpcd(kDpcdReceiverCapabilities, capabilities_, "its capabilities") ||
      !readDpcd(kDpcdEdpRevision, std::span(&edpRevision, 1), "its eDP revision")) {
    why = "its DPCD could not be read";
  }
  edpRevision_ = edpRevision;
  const auto &caps = capabilities_;
  link_.rate = caps[kMaxLinkRate];
  link_.lanes = caps[kMaxLaneCount] & kLaneCountMask;
  link_.enhancedFraming = caps[kMaxLaneCount] & kEnhancedFraming;
  link_.downspread = 0;
  link_.edpConfiguration = 0;
  std::optional<display::Edid> edid;
  if (!why) {
    edid_ = readEdid();
    edid = display::parseEdid(edid_);
    if (!edid) {
      why = "its EDID could not be read";
    } else if (edid->timings.empty() || edid->timings.front().interlaced) {
      why = "its EDID gives no mode to light it at";
    } else if (!dp::trainable({link_.rate, link_.lanes})) {
      why = "its link is not one this driver can train";
    } else if (!dp::Link{link_.rate, link_.lanes}.carries(edid->timings.front())) {
      why = "its link cannot carry its mode";
    }
  }
  base::logInfo(
      "  DPCD %x.%x, eDP revision %x, at most %u lanes at %x (downspread %x, TPS3 %s, eDP "
      "configuration %02x, training interval %02x); EDID %s.",
      caps[0] >> 4, caps[0] & 0xf, edpRevision_, link_.lanes, link_.rate, caps[kMaxDownspread],
      (caps[kMaxLaneCount] & kTps3Supported) ? "yes" : "no", caps[kEdpConfigurationCap],
      caps[kTrainingAuxReadInterval], edid ? edid->name.c_str() : "unread");
  if (why) {
    base::logError("Not lighting the dark panel: %s.", why);
    edid_.clear();
    co_await powerPanel(false);
    co_return false;
  }
  mode_ = edid->timings.front();

  // The clocks: the mode's, and the DP reference clock firmware set, which the first DP DTO's
  // modulo holds if firmware used it, and the deep sleep DTO's otherwise.
  pixelClockKhz_ = mode_.pixelClockKhz;
  displayClockMhz_ = displayClockFor(pixelClockKhz_);
  const char *reference = "the first DP DTO's modulo";
  dpReferenceHz_ = mmio_.read(kDpDto0Modulo);
  if (!dpReferenceHz_) {
    reference = "the deep sleep DTO's modulo";
    dpReferenceHz_ = mmio_.read(kDccgDsDtoModulo);
  }
  if (!dpReferenceHz_) {
    reference = "amdgpu's default";
    dpReferenceHz_ = kDefaultDpReferenceHz;
  }
  dprefclkMhz_ = (dpReferenceHz_ + 999999) / 1000000;
  dentist_ = mmio_.read(kDentistDispclkCntl);
  auto refresh = mode_.refreshMillihertz();
  base::logInfo(
      "  Lighting it at %ux%u at %u.%03u Hz, %u kHz (display clock %u MHz), over %u lanes "
      "at %x%s; DP reference %u Hz from %s.",
      mode_.width, mode_.height, refresh / 1000, refresh % 1000, pixelClockKhz_, displayClockMhz_,
      link_.lanes, link_.rate, link_.enhancedFraming ? " with enhanced framing" : "",
      dpReferenceHz_, reference);
  co_return true;
}

bool Panel::setPixelClock() {
  mmio_.write(kDpDto0Modulo, dpReferenceHz_);
  uint32_t parameters[4] = {pixelClockKhz_ * 10,
                            uint32_t{atom::kPllDpDto} | (uint32_t{path_.encoder & 0xffu} << 8) |
                                (uint32_t{atom::kModeDp} << 16),
                            0};
  return atom(atom::kSetPixelClock, parameters, "the pixel clock");
}

base::Async<bool> Panel::startStream() {
  dark_ = false;
  // The first front end on the first timing generator, with the mode's attributes.
  frontEnd_ = 0;
  dp_.setStreamAttributes(frontEnd_, 0, mode_);

  // The DIG in DP mode, then the link. The transmitter's enable table rewrites DIG_BE_CNTL, so as
  // dce110_enable_stream does, the back end is connected to the front end (and its hot plug pin
  // chosen again) once the link is up.
  mmio_.modify(link(kDigBeCntl), kDigMode, 0);
  if (!co_await powerPanel(true)) {
    co_return false;
  }
  if (!co_await trainLink()) {
    co_return false;
  }
  auto trained = mmio_.read(link(kDigBeCntl));
  dp_.connect(frontEnd_);
  base::logInfo("DIG_BE_CNTL %08x after training, %08x with the front end connected.", trained,
                mmio_.read(link(kDigBeCntl)));
  dp_.unblank(frontEnd_, pixelClockKhz_, {link_.rate, link_.lanes});
  co_return true;
}

bool Panel::atom(unsigned table, std::span<uint32_t> parameters, const char *what) {
  return bios_.run(mmio_, table, parameters, what);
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
            return dp_.aux().read(kDpcdSinkStatus, std::span(&status, 1)) &&
                   (status & kReceivePort0Ready);
          },
          kSinkReadyTimeout, std::chrono::microseconds(1000));
      if (!ready) {
        base::logWarning("The panel did not report itself ready for video (sink status %02x).",
                         status);
      }
    }
    transmitter(atom::kActionBacklightOn, atom::kModeDp, kAllLanes, 0,
                "switching the backlight on");
  } else {
    transmitter(atom::kActionBacklightOff, atom::kModeDp, kAllLanes, 0,
                "switching the backlight off");
  }
  co_return true;
}

// dce110_edp_power_control and dce110_edp_wait_for_hpd_ready.
base::Async<bool> Panel::powerPanel(bool on) {
  if (on == panelPowered()) {
    co_return true;
  }
  if (!on) {
    transmitter(atom::kActionPowerOff, atom::kModeDvi, kAllLanes, 0,
                "switching the panel's power off");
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
  if (!transmitter(atom::kActionPowerOn, atom::kModeDvi, kAllLanes, 0,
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

base::Async<bool> Panel::trainLink() {
  DisplayPortLink::Settings settings;
  settings.link = {link_.rate, link_.lanes};
  settings.enhancedFraming = link_.enhancedFraming;
  settings.downspread = link_.downspread;
  settings.capabilities = dp::Capabilities::from(capabilities_);
  settings.edp = true;
  co_return co_await dp_.train(settings, kTrainingAttempts);
}

base::Async<bool> Panel::powerDown() {
  // Everything restoreEngine writes back, as it is now.
  save(kClockState, clocks_);
  save(kHubState, hub_);
  save(kHubpAperture, aperture_);
  std::vector<Saved> hpdState;
  save(kHpdState, hpdState, &Panel::hpd);
  save(kAuxState, linkState_, &Panel::aux);
  linkState_.insert(linkState_.end(), hpdState.begin(), hpdState.end());
  dentist_ = mmio_.read(kDentistDispclkCntl);
  saved_ = true;
  logState("before switching the panel off");

  // core_link_disable_stream for eDP: the backlight off, then the stream, from the next vertical
  // blank (enc1_stream_encoder_dp_blank), then the sink idle.
  co_await lightBacklight(false);
  co_await dp_.blank(frontEnd_);
  if (edpRevision_ >= kEdp12) {
    uint8_t status = 1;
    (void)co_await until(
        [this, &status] {
          return !dp_.aux().read(kDpcdSinkStatus, std::span(&status, 1)) || !status;
        },
        kSinkIdleTimeout, std::chrono::microseconds(100));
  }

  // dp_disable_link_phy and disable_link_output: the sink to D3, the PHY off and its encoder reset,
  // the stream's front end disconnected, then the panel's power.
  dp_.disable(true);
  dp_.disconnect(frontEnd_);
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
  return atom(atom::kAsicInit, parameters, "initializing the chip");
}

void Panel::gateClocks(const Mmio &mmio) {
  if (base::commandLineOption("displaycg") == "0") {
    return;
  }
  if (mmio.read(kDcfclkCntl) & kDcfclkGateDisable) {
    base::logInfo("Letting the display controller's clock gate, which firmware left running.");
    mmio.modify(kDcfclkCntl, kDcfclkGateDisable, 0);
  }
}

base::Async<bool> Panel::restoreEngine() {
  if (!saved_) {
    base::logError("Not setting the display engine up: nothing was recorded before the panel went "
                   "off.");
    co_return false;
  }
  logState("before setting the display engine up");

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
  if (!atom(atom::kEnableDispPowerGating, gating, "the display engine's golden settings")) {
    co_return false;
  }
  for (unsigned pipe = 0; pipe < kPipes; ++pipe) {
    uint32_t parameters[4] = {pipe | (uint32_t{kPipeDisable} << 8)};
    if (!atom(atom::kEnableDispPowerGating, parameters, "disabling a pipe")) {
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
    report("SetHardMinDcefclkByFreq",
           smu.send(smu10::kSetHardMinDcefclkByFreq, Panel::kMinDcefClock));
    report("SetMinDeepSleepDcefclk",
           smu.send(smu10::kSetMinDeepSleepDcefclk, Panel::kMinDeepSleepDcefClock));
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
  gateClocks(mmio_);

  // dcn10_link_encoder_hw_init: the PHY's initialization, the AUX channel's hot plug pin and
  // receive window (dcn10_aux_initialize), and the DIG's hot plug pin (hpd_initialize).
  if (!transmitter(atom::kActionInit, atom::kModeDp, kAllLanes, 0, "initializing the PHY")) {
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

  // The hub's view of the frame buffer, with the watermarks it had, taken at once
  // (hubbub1_wm_change_req_wa), and the pipe's system aperture, which every pipe takes from the
  // first.
  restore(hub_);
  mmio_.modify(kDchubbubWatermarkChangeCntl, kWatermarkChangeRequest, 0);
  mmio_.modify(kDchubbubWatermarkChangeCntl, 0, kWatermarkChangeRequest);
  restore(aperture_);

  // The display is a driver's again (bios_set_scratch_acc_mode_change).
  mmio_.modify(kBiosScratch6, 0, kBiosAcceleratedMode);
  logState("with the display engine set up again");
  co_return true;
}
} // namespace desktop::amdgpu
