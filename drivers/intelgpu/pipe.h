/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel display pipes
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../displayport/packets.h"
#include "color.h"
#include "fbc.h"
#include "mode.h"
#include "plan.h"
#include "registers.h"
#include "watermarks.h"

#include <base/async.h>
#include <base/clock.h>
#include <base/executor.h>
#include <base/timer.h>
#include <base/waiters.h>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace desktop::intel_gpu {

// A pipe of the display engine with its transcoder, as Linux's intel_display.c, intel_vrr.c,
// skl_universal_plane.c, intel_cursor.c, intel_color.c and intel_fbc.c drive them on display 30:
// the timing generator, the first plane, the cursor and the color blocks, flips and their
// interrupts, and on pipe A, compression of the plane's frame buffer. The engine around it gives
// it its power well, its share of the display buffer and the link it feeds (Engine).
class Pipe {
public:
  // The plane's watermarks and buffer while it scans out a linear surface, whose cursor and line
  // time hold for either layout, and a Tile4 one.
  struct Marks {
    watermarks::Values linear;
    watermarks::Values tiled;
    bool operator==(const Marks &) const = default;
  };

  // `name` begins what the log says of what the pipe shows, as "The panel" or "DP-1".
  Pipe(base::Executor &executor, const Mmio &mmio, unsigned index, std::string name)
      : executor_(executor), mmio_(mmio), index_(index), name_(std::move(name)) {}
  Pipe(const Pipe &) = delete;
  Pipe &operator=(const Pipe &) = delete;

  unsigned index() const { return index_; }
  char letter() const { return static_cast<char>('A' + index_); }

  // The pipe's power well came on, or is about to go off, and its interrupt registers with it.
  void powered(bool on);

  // The watermarks and buffer the pipe has from now on. A lit pipe takes them at its next frame.
  // True if a lit one's changed.
  bool setMarks(const Marks &marks);
  // The next frame's start, or a tenth of a second where none comes. Always true.
  base::Async<bool> waitFrame() { return waitVblank(std::chrono::milliseconds(100)); }

  // The transcoder and pipe set up for `plan`, at its fixed refresh or its variable one, with
  // `function` for the DDI they feed (Ddi::function), but not started.
  void configure(const Plan &plan, uint32_t function, bool variable);
  // The transcoder on, and the plane showing `surface`. False, after logging it, if the transcoder
  // did not start.
  base::Async<bool> start(const Plan &plan, const Surface &surface);
  // The cursor and plane off, compression a frame before them. Always true.
  base::Async<bool> hide(const Plan &plan);
  // The transcoder off, and with it what it fed. Always true.
  base::Async<bool> stop(const Plan &plan);
  // Whether the transcoder is on.
  bool running() const;

  // The cursor's 256-pixel picture at GGTT `address`, its top left at (x, y) on the pipe, which may
  // lie partly off it; off where `shown` is false or none of it would be on the pipe.
  struct Cursor {
    uint32_t address = 0;
    int32_t x = 0;
    int32_t y = 0;
    bool shown = false;
  };

  // What changes in the frame a flip shows its surface from: how the pipe converts it, and the
  // cursor, where the plan has one.
  struct Change {
    color::PipeColor color;
    std::optional<Cursor> cursor;
  };

  // Shows `surface` from the next frame, with `change` if there is one, and with variable refresh
  // starts that frame now. The plane takes its stride, format and layout with its address, and the
  // watermarks for its layout. Where the plane is compressed and `surface` cannot be compressed
  // alike, compression stops a frame before the plane changes. Always true.
  base::Async<bool> flip(const Plan &plan, const Surface &surface,
                         std::optional<Change> change = std::nullopt);

  // Waits until the plane scans out `address`, at most `limit`. False if it did not by then. With
  // the pipe's interrupts taken it looks when one arrives; otherwise it polls every millisecond.
  // A flip that stopped compression and shows a surface that can be compressed starts it again
  // once it lands.
  base::Async<bool> landed(uint32_t address, std::chrono::milliseconds limit);

  // The cursor as `cursor` says, taken with its watermarks at the next vertical blank, as a flip
  // is, and pushed with variable refresh. Lighting turns it off.
  void placeCursor(const Plan &plan, const Cursor &cursor);
  bool cursorOn() const { return cursorOn_; }
  // Whether the cursor scans out the picture at `address` now.
  bool cursorShows(uint32_t address) const;

  // Waits until the cursor scans out `address`, at most `limit`, as landed does for the plane.
  base::Async<bool> cursorLanded(uint32_t address, std::chrono::milliseconds limit);

  // Takes the pipe's interrupts from now on: flip done, vblank only while a flip waits, and the
  // first underrun. They are in its power well, so powered() programs them again.
  void takeInterrupts();
  // What the pipe raised, read and acknowledged, waking a flip that waits.
  void interrupt();

  // Fixed or variable refresh on a lit pipe, from the next frame.
  void setVariable(const Plan &plan, bool variable);
  bool variable() const { return variable_; }

  // How the pipe converts what it shows, the cursor with it (Output.setColor): every lighting
  // programs it, and with `lit`, the lit pipe takes it at its next frame, which variable refresh
  // starts at once.
  void setColor(color::PipeColor color, bool lit);

private:
  // The pipe's register, or its transcoder's, from pipe A's.
  uint32_t read(uint32_t offset) const { return mmio_.read(reg::onPipe(offset, index_)); }
  void write(uint32_t offset, uint32_t value) const {
    mmio_.write(reg::onPipe(offset, index_), value);
  }
  void modify(uint32_t offset, uint32_t clear, uint32_t set) const {
    mmio_.modify(reg::onPipe(offset, index_), clear, set);
  }
  base::Async<bool> poll(uint32_t offset, uint32_t mask, uint32_t value,
                         std::chrono::milliseconds limit);
  base::Async<bool> waitVblank(std::chrono::milliseconds limit);
  // With variable refresh, the frame that shows what was written starts now.
  void push();

  void programPlane(const Plan &plan, const Surface &surface);
  // A packet the transcoder sends the display every frame from now on, from the registers at
  // `data`, `enable` turning it on in VIDEO_DIP_CTL.
  void sendPacket(const dp::Packet &packet, uint32_t data, uint32_t enable);
  // The pipe's color registers as color_ says: the LUTs and CSC, and then GAMMA_MODE and
  // PIPE_CSC_MODE, which arm them all for the next frame.
  void writeColor();
  void armColor();
  void logColor() const;
  void writeCursor(const Plan &plan, const Cursor &cursor);
  // Waits, for less than a tenth of a millisecond and only where they are close, until the
  // registers armed so far have latched, so that those armed next all latch together.
  void avoidLatch(const Plan &plan) const;
  void programMarks(const watermarks::Values &marks);
  void programCursorMarks(const watermarks::Values &marks);
  const watermarks::Values &marks() const { return tiled_ ? marks_.tiled : marks_.linear; }
  // The plane's and the cursor's address, which arms what was written of them.
  void armPlane(uint32_t address);
  void armCursor(uint32_t address);
  // PLANE_STRIDE and PLANE_CTL for `surface`, enabled.
  static uint32_t stride(const Surface &surface);
  static uint32_t control(const Surface &surface);

  // The pipe's interrupt registers as gen8_irq_power_well_post_enable and _pre_disable leave them.
  void enableInterrupts();
  void resetInterrupts();
  // Masks or unmasks `bits` of them, where its power well is on.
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
  unsigned index_;
  std::string name_;
  Marks marks_;
  // Whether the plane shows a surface, and what was last written for it and the cursor.
  bool shown_ = false;
  uint32_t planeAddress_ = 0;
  uint32_t cursorAddress_ = 0;
  bool variable_ = false;
  color::PipeColor color_;
  // The frame in which the color registers were last armed on a lit pipe.
  std::optional<uint32_t> colorFrame_;
  // Whether the plane's watermarks are those for a tiled surface.
  bool tiled_ = false;
  // Whether the cursor is on, with its watermarks.
  bool cursorOn_ = false;
  // Whether flips land by interrupt, and whether the pipe's power well, with its interrupt
  // registers, is on.
  bool interrupting_ = false;
  bool powered_ = false;
  // The pipe's interrupts unmasked now, flips waiting, and what the pipe raised since the first of
  // them began.
  uint32_t unmasked_ = 0;
  unsigned waiting_ = 0;
  uint32_t raised_ = 0;
  // How many times the pipe interrupted.
  uint64_t interrupts_ = 0;
  base::Waiters raisedWaiters_{executor_};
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
