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
#include "aux.h"
#include "registers.h"
#include "vbios.h"

#include <array>
#include <base/async.h>
#include <base/executor.h>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace desktop::amdgpu {

// The built-in eDP panel firmware lit, and what it takes to switch it off before a suspend and
// light it again from nothing after waking, which removes the display engine's power and its every
// setting. The sequences are amdgpu's display core's for this one case: the panel, its link and
// stream on the first timing generator and pipe, in firmware's mode. Where that code calls the
// video BIOS (panel power, the PHY, the pixel clock, the engine's golden settings) this does too,
// through the same command tables; link training, the AUX channel and the stream are amdgpu's own
// register sequences. The mode itself is not computed: the pipe's settings are recorded as they
// stand before the panel goes off and written back after. See Waking the display in the README.
class Panel {
public:
  // The data fabric clock amdgpu's display core asked the SMU for as its floor for this panel on
  // the laptop (Reference data in the README), the lowest it reported, in MHz. powerUp asks for
  // it, and the SMU's automatic clock limits keep the fabric's floor at least this.
  static constexpr uint32_t kMinFabricClock = 400;

  // What the panel needs, learned while firmware's picture is up: where the board wired it (from
  // the video BIOS), how firmware drives it (the DIG, its front end, the pixel clock), and the
  // sink's capabilities and the link firmware trained (from its DPCD over AUX). Null, with `why`
  // set, if anything is missing or unlike what the sequences assume; the driver then refuses to
  // suspend.
  // `bios` must outlive it.
  static std::unique_ptr<Panel> attach(base::Executor &executor, const Mmio &mmio, VideoBios &bios,
                                       std::string &why);

  // Records the pipe's configuration, then switches the panel off as amdgpu's display core does
  // when it drops the stream: the backlight off behind black, the stream stopped at the next
  // vertical blank, the sink powered down, the PHY and its encoder off, the panel's power off and
  // the timing generator stopped. The pipe must already be blanked. Always true.
  base::Async<bool> powerDown();

  // amdgpu_device_asic_init, when the video BIOS's scratch says the chip was not set up since power
  // came on, or `always`, as after a reset: its asic_init with the boot-up clocks, which among the
  // rest puts the frame buffer where firmware had it. Waking and resetting run it before anything
  // else touches the chip. True if the chip was set up already or the table ran.
  bool initializeChip(bool always = false);

  // Lights the panel again, from the state waking leaves (and, for a check, from the state
  // powerDown leaves). As amdgpu does on resume: the video BIOS's initialization if it says the
  // chip needs it, VGA left, its golden settings, the display clocks, the link encoder and AUX set
  // up, the first pipe's power domains on, the hub and timing generator written back and started
  // blank, then the panel powered and its link trained, the stream enabled, and the pipe's fetch
  // written back with the pipe blanked. The caller then programs the surface and unblanks, and
  // calls lightBacklight. False, after logging what failed, if any step does; later steps are not
  // run.
  base::Async<bool> powerUp();

  // Switches the panel's backlight enable on, once its sink says it is ready, as
  // dce110_edp_backlight_control does after unblanking; the brightness is the PWM's, which
  // Backlight sets. Or off. Always true.
  base::Async<bool> lightBacklight(bool lit);

  const DisplayPath &path() const { return path_; }

  // The panel's EDID, read over I2C on its AUX channel as it was attached: its base block and
  // first extension, or empty where it could not be read.
  const std::vector<uint8_t> &edid() const { return edid_; }

  // The panel's pixel clock, which firmware set, and the display clock that suffices for it alone.
  uint32_t pixelClockKhz() const { return pixelClockKhz_; }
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
  // dig1transmittercontrol v1.6, as transmitter_control_v1_6 fills it.
  bool transmitter(uint8_t action, uint8_t modeOrLaneSet, uint8_t lanes, uint32_t symbolClock10Khz,
                   const char *what);

  bool readDpcd(uint32_t address, std::span<uint8_t> into, const char *what);
  std::vector<uint8_t> readEdid();
  bool writeDpcd(uint32_t address, std::span<const uint8_t> from, const char *what);
  bool writeDpcd(uint32_t address, uint8_t value, const char *what);

  // Reads each of `group`'s registers, placed by `place` if given, into `into`.
  void save(std::span<const Register> group, std::vector<Saved> &into,
            Register (Panel::*place)(const Register &) const = nullptr);
  void restore(const std::vector<Saved> &saved);

  base::Async<bool> sleep(std::chrono::microseconds time);
  // Polls `reached` every `period` for up to `limit`. True if it was reached.
  base::Async<bool> until(std::function<bool()> reached, std::chrono::microseconds limit,
                          std::chrono::microseconds period);

  bool panelPowered() const;
  base::Async<bool> powerPanel(bool on);
  base::Async<bool> trainLink();
  base::Async<bool> trainOnce();
  void setTrainingPattern(uint32_t pattern);
  void setLaneSettings(uint8_t laneSet);
  void videoIdle();
  void logState(const char *when) const;

  base::Executor &executor_;
  const Mmio &mmio_;
  VideoBios &bios_;
  DisplayPath path_;
  AuxChannel aux_;
  std::vector<uint8_t> edid_;
  // The DIG front end, and so the DP stream encoder, that firmware connected to the first timing
  // generator.
  unsigned frontEnd_ = 0;
  // From the sink's DPCD: its revision, its eDP revision, capabilities 000h-00Fh.
  std::array<uint8_t, 16> capabilities_{};
  uint8_t edpRevision_ = 0;
  // Whether this lighting's training has logged the alternate scrambler reset yet.
  bool assrReported_ = false;
  Link link_;
  // The first timing generator's pixel clock, from the DP DTO firmware programmed.
  uint32_t pixelClockKhz_ = 0;
  uint32_t displayClockMhz_ = 0;
  uint32_t dprefclkMhz_ = 0;
  uint32_t dentist_ = 0;
  // What powerDown recorded.
  std::vector<Saved> clocks_;
  std::vector<Saved> hub_;
  std::vector<Saved> timing_;
  std::vector<Saved> stream_;
  std::vector<Saved> plane_;
  std::vector<Saved> linkState_;
  uint32_t otgControl_ = 0;
  uint32_t vtgControl_ = 0;
  uint32_t frontEndControl_ = 0;
  bool saved_ = false;
  // When powerDown switched the panel's power off, since it must stay off for at least eDP's T12.
  std::optional<std::chrono::steady_clock::time_point> poweredOff_;
};
} // namespace desktop::amdgpu
