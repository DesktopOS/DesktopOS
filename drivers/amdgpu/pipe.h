/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU display pipes past the first
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "bandwidth.h"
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

  // Lights `path`'s display at `timing` with `schedule`, its pipe's part of `bandwidth`, scanning
  // out the surface at GPU `surface`, whose rows are `pitch` pixels apart: `bandwidth`'s clocks and
  // watermarks, the timing generator started black, the stream encoder set up for HDMI with an AVI
  // InfoFrame, the PHY started, then under the timing generator's update lock the pipe's power,
  // fetch, format and blending, and the picture shown. Logs whether frames are going out and
  // whether the pipe underflowed. False, after logging what failed, if a step did; what it got to
  // is put out again.
  base::Async<bool> light(const DisplayPath &path, const display::Timing &timing,
                          const Bandwidth &bandwidth, const Schedule &schedule, uint64_t surface,
                          uint32_t pitch);

  // Puts the display out as amdgpu did when the monitor was unplugged: the picture blanked and the
  // pipe taken out of blending, its fetch stopped and its power gated, the stream muted and its
  // packets stopped, the PHY and its PLL off, the timing generator stopped, then the clocks and
  // watermarks back to what the panel alone was given. Always true.
  base::Async<bool> putOut();

  // The display's link, off behind a blanked picture so the display can sleep, as amdgpu's DPMS
  // off stops it, with the pipe left running: the stream muted, then the PHY off. And on again,
  // as lighting starts it. Each only while lit; startLink is false if the PHY did not start.
  base::Async<bool> stopLink();
  bool startLink();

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

  void setClocks(uint32_t displays, uint32_t fabricMhz, uint32_t displayControllerMhz,
                 uint32_t displayClockMhz, uint32_t deepSleepMhz);
  void writeWatermarks(std::span<const uint32_t> values);
  base::Async<bool> powerDomains(bool on);
  base::Async<bool> startTiming(const Schedule &schedule);
  bool setUpSink();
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
  // Whether the PHY sends the stream: from lighting until stopLink or putOut.
  bool linked_ = false;
  // The hub's watermarks and arbitration settings as they were before the first lighting, which
  // putting the display out goes back to.
  std::vector<uint32_t> aloneWatermarks_;
};

// The driver's ConnectorLighting: pipe 1 for one connector's display at a time, as HDMI, at any
// mode the hub can fetch beside the panel's (calculateBandwidth), scanning out a surface from the
// frame buffer heap, and the pipe's Presenter, which flips it to a client's buffer and shows its
// cursor. Pipes 2 and 3, and DisplayPort displays, are not lit yet (see Lighting a connector in
// the README).
class PipeLighting final : public ConnectorLighting {
public:
  // `panelPixelClockKhz` and `panelDisplayClockMhz` are the panel's (Panel). `levels` are the
  // clocks the bandwidth calculation chooses among, which may be filled in later. `bios`, `heap`
  // and `levels` must outlive it.
  PipeLighting(base::Executor &executor, const Mmio &mmio, VideoBios &bios, CarveOutHeap &heap,
               const ClockLevels &levels, uint32_t panelPixelClockKhz,
               uint32_t panelDisplayClockMhz);

  base::Async<SystemCallError> light(const Connector &connector, const display::Timing &timing,
                                     Surface &surface) override;
  base::Async<bool> putOut(const Connector &connector) override;
  base::Async<bool> powerLink(const Connector &connector, bool on) override;
  Presenter *presenter(const Connector &connector) override;

  // The pipe's Presenter, whose flip interrupt the driver passes on.
  Presenter &pipePresenter() { return presenter_; }

private:
  // The panel's mode and this display's together, each surface in `tiling`.
  Bandwidth bandwidthFor(const display::Timing &timing, bool hdmi, SurfaceTiling tiling) const;

  const Mmio &mmio_;
  Pipe pipe_;
  Presenter presenter_;
  CarveOutHeap &heap_;
  const ClockLevels &levels_;
  uint32_t panelPixelClockKhz_;
  // The connector the pipe shows, by identifier, and the surface it scans out.
  uint32_t owner_ = 0;
  std::optional<CarveOutRange> surface_;
};
} // namespace desktop::amdgpu
