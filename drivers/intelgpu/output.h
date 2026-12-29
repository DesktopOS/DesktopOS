/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   An output the driver lights
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "color.h"
#include "pipe.h"
#include "plan.h"
#include "present.h"

#include <array>
#include <base/async.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <chrono>
#include <cstdint>
#include <desktop/framebuffer.h>
#include <display.rpc.h>
#include <display/showing.h>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace desktop::intel_gpu {

// What an output's display is lit with: the built-in panel's part of the engine, or a monitor's.
class Lighting {
public:
  virtual ~Lighting() = default;

  virtual Pipe &pipe() = 0;
  // What it is lit for, its surfaces and cursor's pictures with it.
  virtual const Plan &plan() const = 0;

  // The display lit showing `surface`. False, after logging why, with it left dark.
  virtual base::Async<bool> light(const Surface &surface, bool variable) = 0;
  // And dark. Always true.
  virtual base::Async<bool> darken() = 0;

  // Fixed or variable refresh on the lit display, from the next frame.
  virtual void setVariable(bool variable) = 0;

  // The backlight's level (Output.setBrightness), shown at once with `lit`, or nothing where the
  // display has none this driver controls.
  virtual std::optional<uint16_t> brightness() const { return std::nullopt; }
  // The backlight's light at level 0 as a share of its brightest.
  virtual float dimmest() const { return 0; }
  virtual void setBrightness(uint16_t, bool) {}
};

// What Output.setColor's transform becomes in a pipe's color registers, or nothing for one they
// cannot hold.
std::optional<color::PipeColor> pipeColorOf(::ColorTransform::Reader transform);

// An output lit by the driver, the panel's or a monitor's: the copy callers draw into, the surfaces
// of the display's own it is copied to, clients' buffers the GPU service presents, the cursor, and
// blanking by turning the display off. Every change to what is lit is made under one lock, so a
// flush cannot flip while the display is being lit or darkened, and each flip waits for the one
// before it to land.
class PipeOutput final : public rpc::Output::Service {
public:
  // Where the processor reaches the plan's surfaces and the cursor's pictures. With two surfaces
  // the picture is copied into the one not on the screen, and with one into that. `cached` says the
  // processor reaches them through its caches, which the display does not snoop.
  struct Canvas {
    std::array<volatile uint8_t *, 2> surfaces{};
    std::array<volatile uint8_t *, 2> cursors{};
    bool cached = false;
  };

  // `name` begins what the log says of it, as "The panel". The framebuffer, whose size never
  // changes, holds `most`.
  PipeOutput(base::Executor &executor, Lighting &lighting, std::string name, Presenting::Size most);

  // The display lit for the lighting's plan, showing the framebuffer on `canvas`, or with `keep`
  // what its first surface already holds. False if it did not light, though the output has its mode
  // and tries again as it unblanks and wakes.
  base::Async<bool> start(const Canvas &canvas, bool keep);

  // The display dark, with no mode, no client's buffer and no cursor, and the canvas no longer
  // used. Always true.
  base::Async<bool> putOut();

  // Between start and putOut, and its mode, or zero by zero.
  bool on() const { return size().width != 0; }
  Presenting::Size size() const { return {layout_.width, layout_.height}; }
  // Whether the display is lit now, neither blanked nor asleep.
  bool shows() const { return lit_ && !blanked_ && !suspended_; }

  // The display lit again as it was, for a link that failed. False if it did not light.
  base::Async<bool> relight();

  // Variable refresh on or off, from the next frame while lit, and kept for the next lighting.
  // With it each flip starts its frame at once, so the display refreshes as often as the picture
  // changes, between its range's limits. False where the display has none.
  base::Async<bool> setVariable(bool variable);
  bool variable() const { return variable_; }

  // How the pipe converts what it shows (Output.setColor), from the next frame or `withPicture`
  // from the next picture flushed or presented. Always true.
  base::Async<bool> convert(color::PipeColor color, bool withPicture = false);

  // Around a suspend to idle: the display dark, as blanking leaves it, so the engine reads no
  // memory until the machine wakes, and then lit again unless it was blanked. Meanwhile flushes
  // only gather their rectangles, and a client's buffer presented waits, as present says. Resuming
  // is false if the display did not light again.
  base::Async<bool> suspend();
  base::Async<bool> resume();

  // Presenting, for this output.
  base::Async<SystemCallError> present(Presenting::Image image, std::function<void()> done);
  base::Async<bool> release(const void *owner);

  // `caller`'s channel has ended: drops the calls it left waiting here.
  void forget(const base::rpc::Server &caller);

  base::rpc::Handled mode(ModeContext context) override;
  base::rpc::Handled frame(FrameContext context) override;
  base::rpc::Handled flush(FlushContext context) override;
  base::rpc::Handled showing(ShowingContext context) override;
  base::rpc::Handled blank(BlankContext context) override;
  base::rpc::Handled watch(WatchContext context) override;
  base::rpc::Handled brightness(BrightnessContext context) override;
  base::rpc::Handled setBrightness(SetBrightnessContext context) override;
  base::rpc::Handled setCursor(SetCursorContext context) override;
  base::rpc::Handled moveCursor(MoveCursorContext context) override;
  base::rpc::Handled setColor(SetColorContext context) override;

private:
  using Image = Presenting::Image;

  // How long a flip waits for its surface to be scanned out: past a frame at the slowest refresh.
  static constexpr std::chrono::milliseconds kFlipLimit{100};
  // More rectangles than this waiting for a surface are taken as the whole frame.
  static constexpr size_t kMostPending = 64;

  struct Damage {
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
  };

  // A client's buffer flipped to and not yet scanned out, and what runs once it is.
  struct InFlight {
    Image image;
    std::function<void()> done;
  };

  unsigned surfaces() const { return canvas_.surfaces[1] ? 2 : 1; }
  // One of the display's own surfaces.
  Surface own(unsigned index) const;
  // What lighting the display shows: the client's buffer last presented, or its own surface brought
  // up to the framebuffer.
  Surface shownSurface();
  // The display lit with that, and the cursor on it. False if it did not light.
  base::Async<bool> light(const char *when);
  // A client's buffer waiting for waking lands unshown, as when a later present or a flush replaced
  // it, or its context closes.
  void letWaitingGo();
  // Waits for a client's buffer in flight to land, under the lock, so nothing flips over it.
  base::Async<bool> settle();
  // Flips to one of the display's own surfaces, with `change`, and waits for it to be scanned out.
  base::Async<bool> flipTo(unsigned index, std::optional<Pipe::Change> change = std::nullopt);
  // The color and cursor held for the next picture, which it takes, or nothing where none is held.
  std::optional<Pipe::Change> takeHeld();
  // Where the cursor is on the pipe, or nothing where there is no memory for its pictures.
  std::optional<Pipe::Cursor> cursor() const;
  void placeCursor();
  void late();
  base::Task watchFlip(uint32_t address);
  template <typename Context> void answer(Context &context) const;
  void modeChanged();
  // A rectangle every surface lacks.
  void damage(const Damage &rectangle);
  void damageAll() { damage({0, 0, layout_.width, layout_.height}); }
  void copyPending(unsigned surface);

  base::Executor &executor_;
  Lighting &lighting_;
  std::string name_;
  base::AsyncMutex lock_;
  // One cursor picture at a time, apart from lock_, so moving the cursor never waits for a flip.
  base::AsyncMutex cursorLock_;
  Canvas canvas_;
  // The client's buffer the plane shows, if it shows one, the one flipped to and not yet seen, and
  // one presented while the machine suspends to idle, which waking shows.
  std::optional<Image> shown_;
  std::optional<InFlight> inFlight_;
  std::optional<InFlight> waiting_;
  base::Waiters landed_;
  FramebufferLayout layout_{};
  uint32_t generation_ = 1;
  base::Pageset frame_;
  base::Vmar frameMapping_;
  uint32_t *pixels_ = nullptr;
  size_t frameSize_ = 0;
  std::array<std::vector<Damage>, 2> pending_;
  unsigned front_ = 0;
  bool lit_ = false;
  bool blanked_ = false;
  bool suspended_ = false;
  bool variable_ = false;
  // The pipe's color held for the next picture, and whether the cursor was given a picture since,
  // which is held with it.
  std::optional<color::PipeColor> heldColor_;
  bool cursorHeld_ = false;
  unsigned lateFlips_ = 0;
  // The cursor: the picture last set, in canvas_.cursors[cursorSlot_], its hot spot, and where
  // moveCursor last put it.
  unsigned cursorSlot_ = 0;
  bool cursorImage_ = false;
  uint32_t hotspotX_ = 0;
  uint32_t hotspotY_ = 0;
  int32_t cursorX_ = 0;
  int32_t cursorY_ = 0;
  bool cursorVisible_ = false;
  bool cursorAnnounced_ = false;
  std::vector<WatchContext> watchers_;
  display::Showing showing_;
};
} // namespace desktop::intel_gpu
