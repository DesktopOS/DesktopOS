/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU display pipes past the first
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "dcn.h"
#include "display.h"
#include "heap.h"
#include "registers.h"
#include "vbios.h"

#include <base/async.h>
#include <base/executor.h>
#include <chrono>
#include <cstdint>
#include <display/edid.h>
#include <functional>
#include <optional>
#include <span>
#include <vector>

namespace desktop::amdgpu {

// What the hub needs to fetch one pipe's mode in time while another pipe is lit, and what lit pipes
// share, as amdgpu's display mode library computes them for every lit pipe together: how the pipe
// requests and its delivery deadlines and time-to-urgent settings (hubp1_program_requestor's and
// hubp1_program_deadline's registers), where the timing generator starts each frame's fetch (its
// global sync), the hub's watermarks, and the display clocks. Recorded from what amdgpu wrote for
// one combination of displays; working them out for any is laptop phase L3 (see Lighting a
// connector in the README).
struct Schedule {
  struct Setting {
    // The first pipe's register, written at the lit pipe's.
    Register reg;
    uint32_t value;
  };

  // The hub's registers, in the order hubp1_setup writes them.
  std::vector<Setting> hub;
  // OTG_VSTARTUP_PARAM, OTG_VUPDATE_PARAM and OTG_VREADY_PARAM, and the line of the timing
  // generator's second vertical interrupt, which amdgpu places by them.
  uint32_t vstartup = 0;
  uint32_t vupdate = 0;
  uint32_t vready = 0;
  uint32_t verticalInterrupt2 = 0;
  // Each watermark set's five, the same in all four sets, in DCHUB reference clocks.
  uint32_t watermarks[kWatermarksPerSet] = {};
  // The display clock and the display controller's deep sleep floor, in MHz, for every lit pipe.
  uint32_t displayClockMhz = 0;
  uint32_t deepSleepMhz = 0;
};

// The schedule amdgpu used for a display at `timing` beside the built-in panel at
// `panelPixelClockKhz`, if one was recorded: so far only the laptop's panel with a 2560x1440
// monitor at 241.5 MHz, from the console capture (The HDMI port in the README).
std::optional<Schedule> recordedSchedule(const display::Timing &timing,
                                         uint32_t panelPixelClockKhz);

// One of the display engine's pipes past the first, lighting a connector's display over TMDS, as
// HDMI through a DP++ adaptor such as the laptop's HDMI port: its timing generator, output pipe,
// blending, DPP and hub, each the pipe's instance, the DIG of the same instance as its stream
// encoder, and the connector's UNIPHY. The sequences are amdgpu's display core's as the laptop's
// console capture recorded them; where amdgpu calls the video BIOS (the PHY's PLL, the stream
// encoder's setup, the transmitter), this does too, with parameters checked against the capture by
// replaying the laptop's own video BIOS (see Lighting a connector in the README). The pipe scans
// out a linear 32-bit surface the caller owns. The first pipe and the panel are the Presenter's and
// the Panel's; this touches only what the two share, the display clocks and the hub's watermarks.
class Pipe {
public:
  // `instance` is 1, 2 or 3. While only the panel is lit, the display clock it needs is
  // `aloneDisplayClockMhz`. `bios` must outlive it.
  Pipe(base::Executor &executor, const Mmio &mmio, VideoBios &bios, unsigned instance,
       uint32_t aloneDisplayClockMhz);

  unsigned instance() const { return instance_; }
  bool lit() const { return lit_; }

  // Lights `path`'s display at `timing` with `schedule`, scanning out the surface at GPU `surface`,
  // whose rows are `pitch` pixels apart: the clocks and watermarks for both displays, the timing
  // generator started black, the stream encoder set up for HDMI with an AVI InfoFrame, the PHY
  // started, then under the timing generator's update lock the pipe's power, fetch, format and
  // blending, and the picture shown. Logs whether frames are going out and whether the pipe
  // underflowed. False, after logging what failed, if a step did; what it got to is put out again.
  base::Async<bool> light(const DisplayPath &path, const display::Timing &timing,
                          const Schedule &schedule, uint64_t surface, uint32_t pitch);

  // Puts the display out as amdgpu did when the monitor was unplugged: the picture blanked and the
  // pipe taken out of blending, its fetch stopped and its power gated, the stream muted and its
  // packets stopped, the PHY and its PLL off, the timing generator stopped, then the clocks and
  // watermarks back to what the panel alone was given. Always true.
  base::Async<bool> putOut();

private:
  Register place(const Register &first, uint32_t stride) const {
    return at(first, instance_, stride);
  }
  Register dig(const Register &first) const { return at(first, instance_, kDigStride); }
  Register link(const Register &first) const { return at(first, path_.transmitter, kDigStride); }

  base::Async<bool> sleep(std::chrono::microseconds time);
  base::Async<bool> until(std::function<bool()> reached, std::chrono::microseconds limit,
                          std::chrono::microseconds period);
  bool atom(unsigned table, std::span<uint32_t> parameters, const char *what);
  bool transmitter(uint8_t action, const char *what);
  bool pixelClock(uint32_t kilohertz, const char *what);

  void setClocks(uint32_t displays, uint32_t displayClockMhz, uint32_t deepSleepMhz);
  void writeWatermarks(std::span<const uint32_t> values);
  base::Async<bool> powerDomains(bool on);
  base::Async<bool> startTiming(const Schedule &schedule);
  bool startStream();
  base::Async<bool> showPlane(const Schedule &schedule, uint64_t surface, uint32_t pitch);
  void lock();
  void unlock();
  base::Async<bool> report();

  base::Executor &executor_;
  const Mmio &mmio_;
  VideoBios &bios_;
  unsigned instance_;
  uint32_t aloneDisplayClockMhz_;
  DisplayPath path_;
  display::Timing timing_;
  bool lit_ = false;
  // The hub's watermarks and arbitration settings as they were before the first lighting, which
  // putting the display out goes back to.
  std::vector<uint32_t> aloneWatermarks_;
};

// The driver's ConnectorLighting: pipe 1 for one connector's display at a time, as HDMI, at a mode
// with a recorded Schedule beside the panel, scanning out a surface from the frame buffer heap,
// and the pipe's Presenter, which flips it to a client's buffer and shows its cursor. Pipes 2 and
// 3, and DisplayPort displays, wait for the schedules to be worked out (L3).
class PipeLighting final : public ConnectorLighting {
public:
  // `panelPixelClockKhz` and `panelDisplayClockMhz` are the panel's (Panel). `bios` and `heap` must
  // outlive it.
  PipeLighting(base::Executor &executor, const Mmio &mmio, VideoBios &bios, CarveOutHeap &heap,
               uint32_t panelPixelClockKhz, uint32_t panelDisplayClockMhz);

  base::Async<SystemCallError> light(const Connector &connector, const display::Timing &timing,
                                     Surface &surface) override;
  base::Async<bool> putOut(const Connector &connector) override;
  Presenter *presenter(const Connector &connector) override;

  // The pipe's Presenter, whose flip interrupt the driver passes on.
  Presenter &pipePresenter() { return presenter_; }

private:
  Pipe pipe_;
  Presenter presenter_;
  CarveOutHeap &heap_;
  uint32_t panelPixelClockKhz_;
  // The connector the pipe shows, by identifier, and the surface it scans out.
  uint32_t owner_ = 0;
  std::optional<CarveOutRange> surface_;
};
} // namespace desktop::amdgpu
