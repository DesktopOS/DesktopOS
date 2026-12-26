/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU DisplayPort link
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../displayport/dpcd.h"
#include "aux.h"
#include "registers.h"
#include "stream.h"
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

namespace desktop::amdgpu {

// One DisplayPort link through a UNIPHY, as amdgpu's display core drives a single-stream link on
// DCN 1.0: the sink's DPCD over the path's AUX channel, the PHY through the video BIOS's
// transmitter table, link training over the UNIPHY's DIG and its DP encoder, and a DP stream
// encoder's stream on the link. The built-in eDP panel's link is one (Panel), and so is a
// connector's DisplayPort display's (Pipe). See DisplayPort displays in the README.
class DisplayPortLink {
public:
  // `name` says whose link it is in the log, as "the panel" or "DP-2". `bios` must outlive it.
  DisplayPortLink(base::Executor &executor, const Mmio &mmio, VideoBios &bios,
                  const DisplayPath &path, std::string name);

  const DisplayPath &path() const { return path_; }
  AuxChannel &aux() { return aux_; }

  // The sink's DPCD, logging what failed, naming `what` was read or written.
  bool readDpcd(uint32_t address, std::span<uint8_t> into, const char *what);
  bool writeDpcd(uint32_t address, std::span<const uint8_t> from, const char *what);
  bool writeDpcd(uint32_t address, uint8_t value, const char *what);

  // dig1transmittercontrol v1.6 for the path's UNIPHY, as transmitter_control_v1_6 fills it, with
  // no front end named (dig_encoder_sel_to_atom gives 0 on DCN, since the driver connects it
  // itself). False, after logging, if the table failed.
  bool transmitter(uint8_t action, uint8_t modeOrLaneSet, uint8_t lanes, uint32_t symbolClock10Khz,
                   const char *what);

  // dcn10_link_encoder_hw_init, as amdgpu runs it on every link encoder as it sets the display
  // engine up: the PHY's INIT, the AUX channel following the hot plug pin with the widest receive
  // window (dcn10_aux_initialize), and the DIG's hot plug pin (hpd_initialize). False if the table
  // failed.
  bool initialize();

  // What a training trains to.
  struct Settings {
    dp::Link link;
    bool enhancedFraming = false;
    // DOWNSPREAD_CTRL as written: amdgpu's 0.5% for a DisplayPort display, the panel's as firmware
    // trained it.
    uint8_t downspread = 0;
    // The sink's receiver capabilities: its revision, training patterns and training interval,
    // and for eDP its alternate scrambler reset.
    dp::Capabilities capabilities;
    // An eDP panel: its alternate scrambler reset where it takes it, the source's half left as it
    // reads back, rather than the source in DisplayPort's default panel mode.
    bool edp = false;
  };

  // One attempt of perform_link_training_with_retries: the encoder set for the lanes and the PHY
  // started at the link's rate (dp_enable_link_phy), the sink woken, then
  // dp_perform_8b_10b_link_training's clock recovery and channel equalization, as
  // decide_8b_10b_training_settings sets them up for a sink without repeaters, the training
  // patterns the sink takes, and on success the link sending idle patterns for the stream. The PHY
  // stays on either way.
  base::Async<dp::Training> trainOnce(const Settings &settings);

  // perform_link_training_with_retries at `settings` without falling back: up to `attempts`, each
  // after the last disabled the link and waited longer. True once the link trained; otherwise
  // the link is left off.
  base::Async<bool> train(const Settings &settings, unsigned attempts);

  // dp_verify_link_cap: trains from `settings`' link down, falling back as amdgpu does after each
  // failure, and leaves the link off. The fastest link that trained, or nothing.
  base::Async<std::optional<dp::Link>> verify(Settings settings);

  // dp_disable_link_phy: the sink told to sleep, the PHY off through the transmitter table and the
  // encoder's training reset (link_encoder_disable), in DisplayPort's default panel mode unless
  // the link is eDP's.
  void disable(bool edp = false);

  // For a stream encoder `frontEnd` on timing generator `generator`, as
  // enc1_stream_encoder_dp_set_stream_attribute sets a DisplayPort stream up for a picture sent as
  // `signal`, with the front end's symbol clock on: the stream's attributes for `timing`, and no
  // secondary data packets.
  void setStreamAttributes(unsigned frontEnd, unsigned generator, const display::Timing &timing,
                           const Signal &signal = {});

  // dce110_enable_stream's connection, once the link is up, which the transmitter's enable
  // rewrites: the path's DIG fed from `frontEnd`, in DisplayPort mode, on the path's hot plug pin.
  void connect(unsigned frontEnd);
  // And disconnected.
  void disconnect(unsigned frontEnd);

  // enc1_stream_encoder_dp_unblank: `frontEnd`'s stream on the link at `link`, for a pixel clock
  // of `pixelClockKhz`, with the M/N video clock ratio started at its nominal value and then
  // measured, from the next frame.
  void unblank(unsigned frontEnd, uint32_t pixelClockKhz, const dp::Link &link);

  // enc1_stream_encoder_dp_blank: `frontEnd`'s stream stopped at the start of the next vertical
  // blank and waited for, then the encoder told to ignore the timing generator. Always true.
  base::Async<bool> blank(unsigned frontEnd);

  // The link's lanes' status (DPCD 202h to 207h), as dp_read_hpd_rx_irq_data reads them, and
  // whether `lanes` of them have lost what training gave them, as dp_parse_link_loss_status
  // decides: clock recovery, equalization, symbol lock or interlane alignment. A link whose status
  // cannot be read is taken as lost.
  bool lost(uint8_t lanes);

  base::Async<bool> sleep(std::chrono::microseconds time);
  // Polls `reached` every `period` for up to `limit`. True if it was reached.
  base::Async<bool> until(std::function<bool()> reached, std::chrono::microseconds limit,
                          std::chrono::microseconds period);

private:
  Register link(const Register &first) const;
  Register aux(const Register &first) const;

  void setTrainingPattern(uint32_t pattern);
  void setLaneSettings(const dp::Link &link, uint8_t laneSet);
  void videoIdle(bool edp);
  void setPanelMode(bool edp, const dp::Capabilities &capabilities);

  base::Executor &executor_;
  const Mmio &mmio_;
  VideoBios &bios_;
  DisplayPath path_;
  std::string name_;
  AuxChannel aux_;
  // Whether this lighting's training has logged the alternate scrambler reset yet.
  bool assrReported_ = false;
};
} // namespace desktop::amdgpu
