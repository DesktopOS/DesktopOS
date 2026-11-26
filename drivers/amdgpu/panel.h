/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU built-in panel
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "atom.h"
#include "dplink.h"
#include "registers.h"
#include "vbios.h"

#include <array>
#include <base/async.h>
#include <base/executor.h>
#include <chrono>
#include <cstdint>
#include <display/edid.h>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace desktop::amdgpu {

// The built-in eDP panel: its link and stream, on the first timing generator and pipe, and what
// switching it off before a suspend and setting the display engine up again after waking take,
// since waking removes the engine's power and its every setting. A Pipe lights the panel on the
// first pipe from nothing, with setPixelClock() and startStream() for the panel's part, both after
// waking and where firmware left it dark. The sequences are amdgpu's display core's for this one
// case. Where that code calls the video BIOS (panel power, the PHY, the pixel clock, the engine's
// golden settings) this does too, through the same command tables; link training, the AUX channel
// and the stream are amdgpu's own register sequences, through the panel's DisplayPortLink. See
// Waking the display in the README.
//
// Firmware lights the panel, except when the machine starts with a laptop's lid closed and a
// monitor connected, when it lights the monitor on the first pipe instead and leaves the panel
// dark, and the panel is lit there in its EDID's mode once wake() has read it (Starting with the
// lid closed in the README).
class Panel {
public:
  // The data fabric clock amdgpu's display core asked the SMU for as its floor for this panel on
  // the laptop (Reference data in the README), the lowest it reported, in MHz. restoreEngine asks
  // for it, and the SMU's automatic clock limits keep the fabric's floor at least this.
  static constexpr uint32_t kMinFabricClock = 400;

  // What the panel needs, learned while firmware's picture is up: where the board wired it (from
  // the video BIOS), how firmware drives it (the DIG, its front end, the pixel clock, and the mode
  // in the first timing generator), and the sink's capabilities and the link firmware trained
  // (from its DPCD over AUX). Where firmware
  // left the panel's DIG off, the panel is dark(), and only where it is wired is known. Null, with
  // `why` set, if anything is missing or unlike what the sequences assume; the driver then refuses
  // to suspend. `bios` must outlive it.
  static std::unique_ptr<Panel> attach(base::Executor &executor, const Mmio &mmio, VideoBios &bios,
                                       std::string &why);

  // Firmware left the panel dark, and no Pipe has lit it since.
  bool dark() const { return dark_; }

  // A dark panel made ready to light, as amdgpu's link encoder and link detection make it: the
  // PHY's INIT, the AUX channel's and DIG's hot plug pin, the pin switched on if firmware left it
  // off, then the panel's power on, its DPCD's capabilities and eDP revision, and its EDID. Its
  // mode is the EDID's preferred timing, and its link the most lanes at the fastest rate the sink
  // takes, as amdgpu trains an eDP panel, without downspread, as firmware trains the laptop's.
  // False, after logging why and with the panel's power off again, if it did not answer, its EDID
  // gives no mode, or the link cannot carry the mode.
  base::Async<bool> wake();

  // The mode the panel is lit in: firmware's, or the one wake() chose.
  const display::Timing &mode() const { return mode_; }

  // The panel's power off again, where wake() powered it but it is not lit after all. Always true.
  base::Async<bool> powerOff() { return powerPanel(false); }

  // For a Pipe lighting the panel on the first pipe, once its timing generator runs: the first DP
  // DTO at the panel's pixel clock, through the video BIOS's pixel clock table, over the DP
  // reference clock firmware set. False, after logging, if the table failed.
  bool setPixelClock();

  // For a Pipe lighting the panel on the first pipe, between its timing and its plane, as
  // core_link_enable_stream starts an eDP stream: the first stream encoder's front end on the
  // first timing generator with the mode's attributes, the DIG in DP mode, the panel powered, the
  // link trained, and the stream unblanked. The panel is not dark() from here, whether or not it
  // worked, since the pipe holds its mode. False, after logging, if the link did not train.
  base::Async<bool> startStream();

  // Records what restoreEngine writes back, then switches the panel off (switchOff) unless it is
  // already. Always true.
  base::Async<bool> powerDown();

  // Switches the panel off as amdgpu's display core does when it drops the stream: the backlight
  // off behind black, the stream stopped at the next vertical blank, the sink powered down, the
  // PHY and its encoder off, the panel's power off and the timing generator stopped. The pipe must
  // already be blanked. A Pipe lights it again from nothing, without restoreEngine, since the rest
  // of the engine is as it was. Always true.
  base::Async<bool> switchOff();

  // Between switchOff and the next startStream.
  bool switchedOff() const { return switchedOff_; }

  // dcn10_link_encoder_hw_init: the PHY's initialization through the transmitter table, the AUX
  // channel's hot plug pin and receive window (dcn10_aux_initialize), and the DIG's hot plug pin
  // (hpd_initialize). Waking, lighting a dark panel and lighting it again after switchOff, which
  // reset its encoder, each run it first. False, after logging, if the table failed.
  bool initializeLink();

  // amdgpu_device_asic_init, when the video BIOS's scratch says the chip was not set up since power
  // came on, or `always`, as after a reset: its asic_init with the boot-up clocks, which among the
  // rest puts the frame buffer where firmware had it. Waking and resetting run it before anything
  // else touches the chip. True if the chip was set up already or the table ran.
  bool initializeChip(bool always = false);

  // Lets the display controller's clock gate while idle, as amdgpu's dcn10_init_hw does ("enable
  // all DCN clock gating"), where firmware leaves it running: at bind, and by restoreEngine. Not
  // with displaycg=0 on the boot line, which leaves it as firmware did.
  static void gateClocks(const Mmio &mmio);

  // Sets the display engine up again, from the state waking leaves (and, for a check, from the
  // state powerDown leaves), for a Pipe to light the panel on the first pipe. As amdgpu's
  // dcn10_init_hw does on resume: the video BIOS's initialization if it says the chip needs it,
  // VGA left, its golden settings, the display clocks, the link encoder and AUX set up, the first
  // pipe's power domains on, and what powerDown recorded of the engine's own settings, which
  // firmware made and nothing works out, written back: the clocks' gating and dividers, the AUX
  // PHY and the hot plug pin, the hub's view of the frame buffer, and the pipes' system aperture;
  // then the display controller's clock left to gate (gateClocks).
  // The caller then lights the panel, programs the surface and unblanks, and calls lightBacklight.
  // False, after logging what failed, if any step does; later steps are not run.
  base::Async<bool> restoreEngine();

  // Switches the panel's backlight enable on, once its sink says it is ready, as
  // dce110_edp_backlight_control does after unblanking; the brightness is the PWM's, which
  // Backlight sets. Or off. Always true.
  base::Async<bool> lightBacklight(bool lit);

  const DisplayPath &path() const { return path_; }

  // The panel's EDID, read over I2C on its AUX channel as it was attached: its base block and
  // first extension, or empty where it could not be read.
  const std::vector<uint8_t> &edid() const { return edid_; }

  // The panel's pixel clock, which firmware or wake() set, and the display clock that suffices for
  // it alone.
  uint32_t pixelClockKhz() const { return pixelClockKhz_; }
  // The DP reference clock, in Hz, which every DP DTO's modulo holds.
  uint32_t dpReferenceHz() const { return dpReferenceHz_; }
  uint32_t displayClockMhz() const { return displayClockMhz_; }

  // What amdgpu's display core asked of the SMU for the panel alone on the laptop (Reference data
  // in the README), besides kMinFabricClock: the lowest display controller clock and deep sleep
  // clock it reported, in MHz.
  static constexpr uint32_t kMinDcefClock = 300;
  static constexpr uint32_t kMinDeepSleepDcefClock = 9;

private:
  struct Link {
    uint8_t rate = 0; // LINK_BW_SET, in 0.27 Gbps units.
    uint8_t lanes = 0;
    bool enhancedFraming = false;
    uint8_t downspread = 0; // DOWNSPREAD_CTRL as firmware set it.
    uint8_t edpConfiguration = 0;
  };

  struct Saved {
    Register reg;
    uint32_t value;
  };

  Panel(base::Executor &executor, const Mmio &mmio, VideoBios &bios, DisplayPath path);

  // A register of this panel's DIG, link or stream encoder, AUX channel or hot plug pin.
  Register link(const Register &first) const;
  Register stream(const Register &first) const;
  Register hpd(const Register &first) const;
  Register aux(const Register &first) const;

  // Runs a command table, logging and returning false if it fails (VideoBios::run).
  bool atom(unsigned table, std::span<uint32_t> parameters, const char *what);
  // The link's (DisplayPortLink).
  bool transmitter(uint8_t action, uint8_t modeOrLaneSet, uint8_t lanes, uint32_t symbolClock10Khz,
                   const char *what) {
    return dp_.transmitter(action, modeOrLaneSet, lanes, symbolClock10Khz, what);
  }
  bool readDpcd(uint32_t address, std::span<uint8_t> into, const char *what) {
    return dp_.readDpcd(address, into, what);
  }
  bool writeDpcd(uint32_t address, uint8_t value, const char *what) {
    return dp_.writeDpcd(address, value, what);
  }
  std::vector<uint8_t> readEdid();

  // Reads each of `group`'s registers, placed by `place` if given, into `into`.
  void save(std::span<const Register> group, std::vector<Saved> &into,
            Register (Panel::*place)(const Register &) const = nullptr);
  void restore(const std::vector<Saved> &saved);

  base::Async<bool> sleep(std::chrono::microseconds time) { return dp_.sleep(time); }
  // Polls `reached` every `period` for up to `limit`. True if it was reached.
  base::Async<bool> until(std::function<bool()> reached, std::chrono::microseconds limit,
                          std::chrono::microseconds period) {
    return dp_.until(std::move(reached), limit, period);
  }

  bool panelPowered() const;
  base::Async<bool> powerPanel(bool on);
  // perform_link_training_with_retries at the panel's link, without falling back: the panel
  // trained at firmware's settings once.
  base::Async<bool> trainLink();
  void logState(const char *when) const;

  const Mmio &mmio_;
  VideoBios &bios_;
  DisplayPath path_;
  DisplayPortLink dp_;
  std::vector<uint8_t> edid_;
  // The DIG front end, and so the DP stream encoder, that firmware connected to the first timing
  // generator, or the first, which a Pipe lights a dark panel through.
  unsigned frontEnd_ = 0;
  bool dark_ = false;
  display::Timing mode_;
  // From the sink's DPCD: its revision, its eDP revision, capabilities 000h-00Fh.
  std::array<uint8_t, 16> capabilities_{};
  uint8_t edpRevision_ = 0;
  Link link_;
  // The first timing generator's pixel clock, from the DP DTO firmware programmed.
  uint32_t pixelClockKhz_ = 0;
  uint32_t displayClockMhz_ = 0;
  // The DP reference clock, which the DTO's modulo holds in Hz.
  uint32_t dpReferenceHz_ = 0;
  uint32_t dprefclkMhz_ = 0;
  uint32_t dentist_ = 0;
  // What powerDown recorded for restoreEngine.
  std::vector<Saved> clocks_;
  std::vector<Saved> hub_;
  std::vector<Saved> aperture_;
  std::vector<Saved> linkState_;
  bool saved_ = false;
  bool switchedOff_ = false;
  // When powerDown switched the panel's power off, since it must stay off for at least eDP's T12.
  std::optional<std::chrono::steady_clock::time_point> poweredOff_;
};
} // namespace desktop::amdgpu
