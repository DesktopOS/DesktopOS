/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU display pipes past the first
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "audio.h"
#include "bandwidth.h"
#include "dcn.h"
#include "display.h"
#include "dplink.h"
#include "heap.h"
#include "modeset.h"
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
#include <string>
#include <vector>

namespace desktop::amdgpu {

class Panel;

// One of the display engine's pipes, lighting a connector's display over TMDS, as HDMI through a
// DP++ adaptor such as the laptop's HDMI port, or over DisplayPort: its timing generator, output
// pipe, blending, DPP and hub, each the pipe's instance, the DIG of the connector's UNIPHY as its
// stream encoder, as amdgpu prefers it, and the UNIPHY. The HDMI sequences are amdgpu's display
// core's as the laptop's console capture recorded them; where amdgpu calls the video BIOS (the
// PHY's PLL, the stream encoder's setup, the transmitter), this does too, with parameters checked
// against the capture by replaying the laptop's own video BIOS (see Lighting a connector in the
// README). A DisplayPort display's are amdgpu's display core's for an SST link, through its
// DisplayPortLink (see DisplayPort displays in the README). The pipe scans out a linear 32-bit
// surface the caller owns. Connectors are lit on the pipes past the first; the first is the
// panel's, which the Presenter and the Panel keep once lit, and which this lights only where
// firmware left the panel dark (lightPanel).
class Pipe {
public:
  // `instance` is 0 to 3. While only the panel is lit, the display clock it needs is
  // `aloneDisplayClockMhz`. A DisplayPort display's pixel clock is the pipe's DP DTO, over the DP
  // reference clock of `dpReferenceHz`. `bios` must outlive it.
  Pipe(base::Executor &executor, const Mmio &mmio, VideoBios &bios, unsigned instance,
       uint32_t aloneDisplayClockMhz, uint32_t dpReferenceHz);

  unsigned instance() const { return instance_; }
  bool lit() const { return lit_; }

  // Lights `path`'s display, which the log calls `name`, at `timing` with `schedule`, its pipe's
  // part of `bandwidth`, scanning out the surface at GPU `surface`, whose rows are `pitch` pixels
  // apart: `bandwidth`'s clocks and watermarks, a display that takes `audio` given its sound's
  // description and the packets to carry it, the timing generator started black, then over TMDS
  // the stream encoder set up for HDMI with its InfoFrames, the PHY started and the sound let
  // through, or with `dp`, the DisplayPort link trained to it and the stream started on it, either
  // sending its pixels as `signal`; then under the timing generator's update lock the pipe's power,
  // fetch, format, output matrix and blending, and the picture shown. Logs whether frames are going
  // out and whether the pipe underflowed. False, after logging what failed, if a step did; what it
  // got to is put out again.
  base::Async<bool> light(const DisplayPath &path, const std::string &name,
                          const display::Timing &timing, const Bandwidth &bandwidth,
                          const Schedule &schedule, uint64_t surface, uint32_t pitch,
                          const std::optional<SinkAudio> &audio,
                          const std::optional<DisplayPortLink::Settings> &dp, const Signal &signal);

  // The first pipe's, where firmware left `panel` dark and lit a monitor there: the display
  // firmware lit through `path`'s UNIPHY over TMDS or DisplayPort, as its DIG's mode says, fed by
  // front end `frontEnd` at `pixelClockKhz`, put out as putOut does, leaving the pipe's hub and DPP
  // powered, the hub's watermarks and the clocks alone, for lightPanel. Always true.
  base::Async<bool> putOutFirmware(const DisplayPath &path, unsigned frontEnd,
                                   uint32_t pixelClockKhz);

  // The first pipe's: `panel` lit in its mode as light lights a connector's display, with the DP
  // DTO for its pixel clock, its output formatted for eDP, and the panel's own stream and link
  // (Panel::startStream) in place of HDMI's; the plane is programmed even if the link did not
  // train, so the pipe holds the panel's whole mode. With `show` false, the timing generator and
  // the fetch are left blanked, for the Presenter to unblank. False, after logging, if a step
  // failed; nothing is put out, since the panel keeps the pipe either way.
  base::Async<bool> lightPanel(Panel &panel, const Bandwidth &bandwidth, const Schedule &schedule,
                               uint64_t surface, uint32_t pitch, bool show);

  // Puts the display out as amdgpu did when the monitor was unplugged: the picture blanked and the
  // pipe taken out of blending, its fetch stopped and its power gated, the stream muted and its
  // packets stopped, the PHY and its PLL off, the timing generator stopped, then the clocks and
  // watermarks back to what the panel alone was given. Always true.
  base::Async<bool> putOut();

  // The display's link, off behind a blanked picture so the display can sleep, as amdgpu's DPMS
  // off stops it, with the pipe left running: over TMDS the stream muted, its sound stopped, the
  // PHY off and the audio endpoint disabled, so the HDA codec no longer offers the display; over
  // DisplayPort the stream stopped, the sink told to sleep and the PHY off. And on again, as
  // lighting starts it, a DisplayPort link trained again. Each only while lit; startLink is false
  // if the PHY did not start or the link did not train.
  base::Async<bool> stopLink();
  base::Async<bool> startLink();

  // A DisplayPort link that is on and whose sink says it lost its training, stopped and started
  // again. True if it was not lost or came back.
  base::Async<bool> restoreLink();

private:
  Register place(const Register &first, uint32_t stride) const {
    return at(first, instance_, stride);
  }
  Register dig(const Register &first) const { return at(first, frontEnd_, kDigStride); }
  Register link(const Register &first) const { return at(first, path_.transmitter, kDigStride); }

  base::Async<bool> sleep(std::chrono::microseconds time);
  base::Async<bool> until(std::function<bool()> reached, std::chrono::microseconds limit,
                          std::chrono::microseconds period);
  bool atom(unsigned table, std::span<uint32_t> parameters, const char *what);
  bool transmitter(uint8_t action, const char *what);
  bool pixelClock(uint32_t kilohertz, const char *what);
  // The timing generator's DP DTO at the pixel clock, as dce112_program_pix_clk sets it for a
  // DisplayPort stream: its modulo the DP reference clock, then the video BIOS's pixel clock table.
  bool dpPixelClock();

  void setClocks(uint32_t displays, uint32_t fabricMhz, uint32_t displayControllerMhz,
                 uint32_t displayClockMhz, uint32_t deepSleepMhz);
  void writeWatermarks(std::span<const uint32_t> values);
  // `bandwidth`'s clocks and watermarks, the hub's arbitration as amdgpu sets it.
  void budget(const Bandwidth &bandwidth);
  base::Async<bool> powerDomains(bool on);
  base::Async<bool> startTiming(const Schedule &schedule);
  bool setUpSink();
  // The PHY's symbol clock over TMDS: the character rate the signal's format takes.
  uint32_t characterKhz() const { return tmdsCharacterKhz(timing_.pixelClockKhz, signal_.format); }
  // The DIG's packet memory powered, and a packet put in one of its places, to be sent on every
  // frame once its encoder is told to.
  void powerPackets();
  void writePacket(unsigned index, const InfoPacket &packet);
  // HDMI audio (see HDMI audio in the README): the endpoint, DTO and stream encoder set up for
  // the display's sound, before the timing; the endpoint enabled and samples sent once the PHY
  // is on; and, as the link stops, the samples and the formatter's clock stopped, and once the PHY
  // is off, the endpoint disabled.
  uint32_t endpointRead(uint8_t index);
  void endpointWrite(uint8_t index, uint32_t value);
  void setUpAudio(const SinkAudio &sink);
  void startAudio();
  void muteAudio();
  void stopAudio();
  bool startStream();
  // core_link_enable_stream for DisplayPort: the link encoder initialized, the stream encoder set
  // up on the timing generator, the link trained, the DIG fed from the stream encoder, and the
  // stream unblanked.
  base::Async<bool> startDpStream();
  // In HDR, the packets that say so on a DisplayPort stream.
  void startDpPackets();
  base::Async<bool> showPlane(const Schedule &schedule, uint64_t surface, uint32_t pitch,
                              bool show = true);
  // putOut's parts: the picture black and out of blending, and its fetch stopped; the stream and
  // its link stopped; the timing generator stopped and its clocks off.
  base::Async<bool> blankPlane();
  base::Async<bool> stopStream();
  base::Async<bool> stopTiming();
  void lock();
  void unlock();
  base::Async<bool> report();

  base::Executor &executor_;
  const Mmio &mmio_;
  VideoBios &bios_;
  unsigned instance_;
  uint32_t aloneDisplayClockMhz_;
  uint32_t dpReferenceHz_;
  DisplayPath path_;
  // The stream encoder's DIG: the UNIPHY's own, but firmware's where it lit the display.
  unsigned frontEnd_;
  // A DisplayPort display's link, and what it was trained to; none over TMDS.
  std::optional<DisplayPortLink> dp_;
  std::optional<DisplayPortLink::Settings> dpSettings_;
  // How the stream sends its pixels, and whether in HDR.
  Signal signal_;
  display::Timing timing_;
  // The panel lightPanel is lighting, whose pixel clock is the DP DTO and whose stream is DP.
  Panel *panel_ = nullptr;
  bool lit_ = false;
  // Whether the PHY sends the stream: from lighting until stopLink or putOut.
  bool linked_ = false;
  // Whether the display was given sound, which the link's stops and starts follow.
  bool audible_ = false;
  // The DIG's packet memory power as it was before powerPackets powered it, which stopStream puts
  // back.
  std::optional<uint32_t> packetMemory_;
  // The hub's watermarks and arbitration settings as they were before the first lighting, which
  // putting the display out goes back to.
  std::vector<uint32_t> aloneWatermarks_;
};

// How a pipe is lit beside the other displays when its Presenter may flip it between a linear
// surface, a tiled one and a compressed one: the bandwidth that covers each, so the hub's
// watermarks and clocks suit all three; the pipe's schedule for a linear surface, which it is lit
// with; and its deadlines for the other two, where they differ from the linear ones only in the
// hub's registers (Presenter::setDeadlines). A compressed surface's metadata is taken to have the
// pitch addrlib gives it at the display's width. Where a layout has no deadlines of its own, it is
// fetched to those of the layout before it, and `tiledWhy` or `compressedWhy` says why.
struct PipePlan {
  Bandwidth bandwidth;
  Schedule schedule;
  std::vector<Schedule::Setting> tiledDeadlines;
  std::vector<Schedule::Setting> compressedDeadlines;
  std::string tiledWhy;
  std::string compressedWhy;
};

// The plan for the pipe at `index` among `displays`, each given with a linear surface. Unsupported,
// with the bandwidth's `why`, where they cannot all be fetched in time even so.
PipePlan planPipe(std::span<const FetchedDisplay> displays, size_t index,
                  const ClockLevels &levels);

// The driver's ConnectorLighting: pipe 1 for one connector's display at a time, as HDMI or
// DisplayPort, at any mode the hub can fetch beside the panel's (calculateBandwidth), scanning out
// a surface from the frame buffer heap, and the pipe's Presenter, which flips it to a client's
// buffer and shows its cursor. Pipes 2 and 3 are not lit yet (see Lighting a connector in the
// README).
class PipeLighting final : public ConnectorLighting {
public:
  // `panelPixelClockKhz`, `panelDisplayClockMhz` and `dpReferenceHz` are the panel's (Panel).
  // `levels` are the clocks the bandwidth calculation chooses among, which may be filled in later.
  // `bios`, `heap` and `levels` must outlive it.
  PipeLighting(base::Executor &executor, const Mmio &mmio, VideoBios &bios, CarveOutHeap &heap,
               const ClockLevels &levels, uint32_t panelPixelClockKhz,
               uint32_t panelDisplayClockMhz, uint32_t dpReferenceHz);

  base::Async<SystemCallError> light(const Connector &connector, const display::Timing &timing,
                                     const std::optional<dp::Link> &link, bool hdr,
                                     Surface &surface) override;
  base::Async<std::optional<dp::Link>> verifyLink(const Connector &connector) override;
  base::Async<bool> putOut(const Connector &connector) override;
  base::Async<bool> powerLink(const Connector &connector, bool on) override;
  base::Async<bool> restoreLink(const Connector &connector) override;
  Presenter *presenter(const Connector &connector) override;
  void forgetCursor(const Connector &connector) override;

  // The pipe's Presenter, whose flip interrupt the driver passes on.
  Presenter &pipePresenter() { return presenter_; }

  // The display the pipe shows, as the schedule counts it, if it is lit.
  std::optional<FetchedDisplay> shown() const;

private:
  // The panel's mode and this display's together.
  std::vector<FetchedDisplay> displaysWith(const display::Timing &timing, bool hdmi,
                                           unsigned bits) const;

  base::Executor &executor_;
  const Mmio &mmio_;
  VideoBios &bios_;
  Pipe pipe_;
  Presenter presenter_;
  CarveOutHeap &heap_;
  const ClockLevels &levels_;
  uint32_t panelPixelClockKhz_;
  // The connector the pipe shows, by identifier, and the surface it scans out.
  uint32_t owner_ = 0;
  std::optional<CarveOutRange> surface_;
  // The mode it was lit in, whether over TMDS, and the bits a component it is sent at.
  display::Timing timing_;
  bool tmds_ = false;
  unsigned bits_ = 8;
};
} // namespace desktop::amdgpu
