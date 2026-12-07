/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel Xe3 display engine
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "aux.h"
#include "color.h"
#include "dmc.h"
#include "fbc.h"
#include "mode.h"
#include "phy.h"
#include "registers.h"
#include "vbt.h"
#include "watermarks.h"

#include <array>
#include <base/async.h>
#include <base/clock.h>
#include <base/executor.h>
#include <base/timer.h>
#include <base/waiters.h>
#include <chrono>
#include <cstdint>
#include <display/edid.h>
#include <optional>
#include <string>
#include <utility>

namespace desktop::intel_gpu {

// The panel power sequencer's delays, in milliseconds, as pps_init_delays takes them: the larger of
// the registers firmware left and the VBT's, or eDP's limits where both are zero.
struct PanelDelays {
  uint32_t powerUp = 210;
  uint32_t backlightOn = 50;
  uint32_t backlightOff = 50;
  uint32_t powerDown = 500;
  uint32_t powerCycle = 510;
};

// Everything one lighting of the panel takes, decided once at bind from the EDID, DPCD and VBT.
struct Plan {
  display::Timing timing;
  unsigned bitsPerPixel = 24;
  mode::Link link;
  mode::Ratios ratios;
  mode::Transcoder transcoder;
  // The fixed refresh's timing generator, and where the panel takes it, the variable one's.
  mode::Refresh fixed;
  std::optional<mode::Refresh> variable;
  watermarks::Values marks;
  watermarks::Values variableMarks;
  // The plane's watermarks and buffer while it scans out a Tile4 surface; the rest of `marks`
  // holds for either layout.
  watermarks::Values tiledMarks;
  C10Pll pll{};
  // The sink: its DPCD receiver capabilities, and whether it takes enhanced framing, TPS3 and TPS4.
  std::array<uint8_t, 16> capabilities{};
  bool enhancedFraming = false;
  bool tps3 = false;
  bool tps4 = false;
  PanelDelays delays;
  // The scanout surfaces' GGTT addresses and their stride.
  std::array<uint32_t, 2> surfaces{};
  uint32_t stride = 0;
  // The cursor's two pictures' GGTT addresses, each kCursorBytes, or zero where stolen memory
  // has no room for them.
  std::array<uint32_t, 2> cursors{};
  // Where frame buffer compression's CFB goes: its offset in stolen memory and the most it may
  // take there. The plane is not compressed where that is zero.
  uint32_t compressedBase = 0;
  uint32_t compressedCapacity = 0;
  // The backlight's PWM period and floor in cycles of its clock.
  uint32_t pwmPeriod = 0;
  uint32_t pwmFloor = 0;
};

// What the plane scans out: a surface's address, its stride in bytes, its format as PLANE_CTL
// holds it, and whether it is in Tile4, which the plane reaches through a display page table
// (README.md#tiled-surfaces) whose GGTT address is the address, rather than linear in the GGTT.
struct Surface {
  uint32_t address = 0;
  uint32_t stride = 0;
  uint32_t format = reg::kPlaneFormatXrgb8888;
  bool tiled = false;
  // Tiled and compressed, its metadata in flat CCS (I915_FORMAT_MOD_4_TILED_LNL_CCS), which the
  // plane decompresses as it reads.
  bool compressed = false;
};

// The display engine with pipe A driving the built-in eDP panel through transcoder A, DDI A and its
// C10 PHY, as Linux's xe display code drives it on display 30, and the global state that needs:
// DC states and the display microcontroller, power wells, the display buffer and memory bus. See
// drivers/intelgpu/README.md for the order and what is left out.
class Engine {
public:
  Engine(base::Executor &executor, const Mmio &mmio)
      : executor_(executor), mmio_(mmio), aux_(mmio), phy_(mmio) {}

  AuxChannel &aux() { return aux_; }
  uint32_t read(uint32_t offset) const { return mmio_.read(offset); }

  // The AUX channel's power, which Linux leaves off between uses, on for a while.
  base::Async<bool> powerAux();

  // The state a lighting needs that does not change with it, as icl_display_core_init leaves it
  // with firmware's work already done: DC states off, the power wells pipe A, its port and AUX need
  // on and those it does not off, the VGA plane off, the DBUF's slices and MBUS for one joined
  // pipe, and the display microcontroller loaded from `firmware` where there is one. Logs what it
  // found and did. False if the engine is in no state to light the panel.
  bool initialize(const dmc::Firmware *firmware, const watermarks::Values &marks);

  // The CD clock firmware left, and its PLL's VCO, in kHz; zero if the PLL is off.
  uint32_t cdclkKhz() const;
  uint32_t vcoKhz() const;

  // The panel's power sequencer's delays, from the registers and the VBT's, and the sequencer's
  // registers programmed with them, as pps_init_delays and pps_init_registers do.
  PanelDelays setupPanelPower(const vbt::PowerSequence *vbt);

  // Whether firmware left the panel lit, as the bind finds it.
  bool lit() const;

  // Everything between a dark panel and a lit one, in the order xe's modeset takes: DC states off,
  // the pipe's DMC on, panel power, the PHY's PLL, the DDI and its training, the transcoder and
  // pipe with the timing generator, the plane scanning out `surface`, and the backlight at
  // `duty`. False after logging which step failed, with the panel left dark.
  base::Async<bool> light(const Plan &plan, const Surface &surface, uint32_t duty, bool variable);

  // Everything back: the backlight, plane, pipe and transcoder off, the link and its PHY down, the
  // panel's power off, the DBUF down to one slice and, with a DMC loaded, DC6 allowed.
  base::Async<bool> darken(const Plan &plan);

  // How many times the DMC has entered DC5, which it does on the way to DC6 too, since darken last
  // allowed DC6.
  uint32_t dc5Entries() const;

  // Shows `surface` from the next frame, and with variable refresh starts that frame now. The
  // plane takes its stride, format and layout with its address, and the watermarks for its layout
  // from `plan`. Where the plane is compressed and `surface` cannot be compressed alike,
  // compression stops a frame before the plane changes. Always true.
  base::Async<bool> flip(const Plan &plan, const Surface &surface);

  // Waits until the plane scans out `address`, at most `limit`. False if it did not by then. With
  // the pipe's interrupts taken it looks when one arrives; otherwise it polls every millisecond.
  // A flip that stopped compression and shows a surface that can be compressed starts it again
  // once it lands.
  base::Async<bool> landed(uint32_t address, std::chrono::milliseconds limit);

  // Pipe A's cursor showing the 256-pixel picture at GGTT `address`, its top left at (x, y) on the
  // pipe, which may lie partly off it; off where `shown` is false or none of it would be on the
  // pipe. Taken with its watermarks at the next vertical blank, as a flip is, and pushed with
  // variable refresh. Lighting turns it off.
  void placeCursor(const Plan &plan, uint32_t address, int32_t x, int32_t y, bool shown);
  bool cursorOn() const { return cursorOn_; }

  // Waits until the cursor scans out `address`, at most `limit`, as landed does for the plane.
  base::Async<bool> cursorLanded(uint32_t address, std::chrono::milliseconds limit);

  // Takes pipe A's interrupts from now on, and the display's master with them, which the GPU's
  // interrupt carries (Interrupts::onDisplay): flip done, vblank only while a flip waits, and the
  // first underrun. The pipe's registers are in its power well, so lighting programs them again.
  void takeInterrupts();

  // What the display raised, read and acknowledged as gen11_display_irq_handler does, waking a
  // flip that waits.
  void interrupt();

  // The backlight's duty cycle, while lit.
  void setDuty(uint32_t duty);

  // Fixed or variable refresh on a lit pipe, from the next frame.
  void setVariable(const Plan &plan, bool variable);

  // How the pipe converts what it shows, the cursor with it (Output.setColor): every lighting
  // programs it, and with `lit`, the lit pipe takes it at its next frame, which variable refresh
  // starts at once.
  void setColor(color::PipeColor color, bool lit);

  // Sleeps for `time`. Always true; the coroutines here return a value.
  base::Async<bool> sleep(std::chrono::microseconds time);
  // Polls until the register's `mask` reads `value`, every `period` up to `limit`.
  base::Async<bool> poll(uint32_t offset, uint32_t mask, uint32_t value,
                         std::chrono::microseconds limit, std::chrono::microseconds period);

private:
  // DC states: off, with the DMC's wakelock, as gen9_disable_dc_states does; and DC6 allowed, as
  // skl_enable_dc6 does, where a DMC is loaded.
  void disableDcStates();
  void allowDc6();
  void writeDcState(uint32_t state);
  bool loadDmc(const dmc::Firmware &firmware);
  void enablePipeDmc(bool enable);

  // The DBUF's slices and the MBUS for pipe A alone, joined, with its credits; and for no pipe, one
  // slice and no package C latency to keep to, as intel_dbuf_mbus_pre_ and post_ddb_update and
  // intel_program_dpkgc_latency leave them. False if a slice did not power up.
  bool enableBuffer(const watermarks::Values &marks);
  void shrinkBuffer(const watermarks::Values &marks);

  bool enableWell(unsigned index, unsigned fuse, const char *name);
  void disableWell(unsigned index, const char *name);

  base::Async<bool> panelOn(const PanelDelays &delays);
  base::Async<bool> panelOff(const PanelDelays &delays);
  base::Async<bool> train(const Plan &plan);
  void setPattern(const Plan &plan, uint32_t pattern);
  void programPlane(const Plan &plan, const Surface &surface);
  // The pipe's color registers as color_ says, the LUTs and CSC first and GAMMA_MODE and
  // PIPE_CSC_MODE last, which arm them all for the next frame.
  void programColor();
  void programMarks(const watermarks::Values &marks);
  // PLANE_STRIDE and PLANE_CTL for `surface`, enabled.
  static uint32_t stride(const Surface &surface);
  static uint32_t control(const Surface &surface);
  base::Async<bool> waitVblank(std::chrono::milliseconds limit);
  // Pipe A's interrupt registers as gen8_irq_power_well_post_enable and _pre_disable leave them.
  void enablePipeInterrupts();
  void resetPipeInterrupts();
  // Masks or unmasks `bits` of pipe A's, where its power well is on.
  void unmask(uint32_t bits, bool unmasked);
  // Frame buffer compression of the plane, as intel_fbc.c drives FBC A on display 30: what it is
  // set up for, which a flip must match to keep it on.
  struct Compression {
    uint32_t format = 0;
    uint32_t stride = 0;
    bool tiled = false;
    bool compressed = false;
    uint32_t height = 0;
    uint32_t base = 0;
    fbc::Layout layout;
    bool operator==(const Compression &) const = default;
  };
  // How the plane would be compressed showing `surface`, or nothing where it would not be.
  std::optional<Compression> compressible(const Plan &plan, const Surface &surface) const;
  // Compression on for the surface the plane shows, set up first where it is not, and the CFB
  // made again from the whole plane.
  void compress(const Compression &compression);
  // Compression off where it is on, for a change to the plane that would not keep it.
  void deactivate();
  // Waits for the frame after compression went off to start, where it has not, before the plane
  // changes (Display WA #1198).
  base::Async<bool> settle();
  // Compression's setup undone once it is off: the compressor's clock gated again.
  void disable();
  // The whole plane, as the lines the next flip changes.
  void markDirty(uint32_t height);
  // Waits until the live address register `live` shows `address`, for landed and cursorLanded.
  base::Async<bool> awaitLive(uint32_t live, uint32_t address, std::chrono::milliseconds limit);
  // Wakes a waiting flip at its limit, in case no interrupt does.
  base::Task watchFlips();

  base::Executor &executor_;
  const Mmio &mmio_;
  AuxChannel aux_;
  C10Phy phy_;
  bool dmcLoaded_ = false;
  uint32_t dc5Before_ = 0;
  // When panel power last went off, for the power cycle delay.
  base::MonotonicClock::time_point poweredOff_{};
  base::MonotonicClock::time_point poweredOn_{};
  bool variable_ = false;
  color::PipeColor color_;
  // Whether the plane's watermarks are those for a tiled surface.
  bool tiled_ = false;
  // Whether the cursor is on, with its watermarks.
  bool cursorOn_ = false;
  // Whether flips land by interrupt, and whether pipe A's power well, with its interrupt
  // registers, is on.
  bool interrupting_ = false;
  bool pipePowered_ = false;
  // Pipe A's interrupts unmasked now, flips waiting, and what pipe A raised since the first of
  // them began.
  uint32_t unmasked_ = 0;
  unsigned waiting_ = 0;
  uint32_t raised_ = 0;
  // How many times the display named pipe A.
  uint64_t pipeInterrupts_ = 0;
  base::Waiters pipeRaised_{executor_};
  base::Timer flipTimer_;
  base::Waiters flipTimerArmed_{executor_};
  bool loggedVblankOnly_ = false;
  // Compression: set up (the CFB's base written, its clock ungated), on, and with what; the frame
  // it went off in, until the plane next changes; what a flip waiting to land compresses once it
  // does; and whether an underrun turned it off for good.
  bool compressionSetUp_ = false;
  bool compressing_ = false;
  Compression compression_;
  std::optional<uint32_t> stoppedFrame_;
  std::optional<std::pair<uint32_t, Compression>> compressAfter_;
  bool compressionFailed_ = false;
  // When compression last went on, and whether the first flip a second after that has logged how
  // much of the plane was compressed.
  base::MonotonicClock::time_point compressedAt_{};
  bool loggedCompressing_ = false;
  bool announcedCompression_ = false;
};
} // namespace desktop::intel_gpu
